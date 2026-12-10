/**
 * @file tkl_bluetooth_classic.c
 * @brief T5AI (BK7258) TKL implementation for Classic Bluetooth (BR/EDR):
 *        GAP discovery/pairing, SPP client, and A2DP Source + SBC encoder.
 *
 * @copyright Copyright (c) 2021-2026 Tuya Inc. All Rights Reserved.
 */

#include "tkl_bluetooth_classic.h"
#include "tkl_memory.h"
#include "tkl_system.h"

#include <string.h>

#if defined(CONFIG_BT) && (CONFIG_BT == 1)

#include "components/bluetooth/bk_dm_bluetooth.h"
#include "components/bluetooth/bk_dm_bluetooth_types.h"
#include "components/bluetooth/bk_dm_bt_types.h"
#include "components/bluetooth/bk_dm_bt.h"
#include "components/bluetooth/bk_dm_gap_bt_types.h"
#include "components/bluetooth/bk_dm_gap_bt.h"
#include "components/bluetooth/bk_dm_spp.h"
#include "components/bluetooth/bk_dm_a2dp_types.h"
#include "components/bluetooth/bk_dm_a2dp.h"
#include "modules/sbc_encoder.h"

/* Ethermind host symbols exported by libbluetooth_host_dm_dual_ap.a */
extern uint16_t BT_hci_write_inquiry_mode(uint8_t inquiry_mode);
extern uint16_t appl_a2dp_media_write_with_sbc_frame_head(uint8_t  frame_count,
                                                          uint8_t *data,
                                                          uint16_t len);

static TKL_BT_CLASSIC_GAP_CB_T      sg_gap_cb = NULL;
static TKL_BT_CLASSIC_SPP_CB_T      sg_spp_cb = NULL;
static TKL_BT_CLASSIC_A2DP_SRC_CB_T sg_a2dp_cb = NULL;
static SbcEncoderContext           *sg_sbc_ctx = NULL;
static uint8_t                      sg_pin_attempt = 0;
static BOOL_T                       sg_inited = FALSE;

static void __copy_utf8(char *dst, size_t dst_size, const uint8_t *src, size_t src_len)
{
    if (dst == NULL || dst_size == 0 || src == NULL || src_len == 0) {
        return;
    }
    size_t n = (src_len < dst_size - 1) ? src_len : (dst_size - 1);
    size_t out = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = src[i];
        if (c == 0) {
            break;
        }
        if (c < 0x20 || c == 0x7F) {
            continue;
        }
        dst[out++] = (char)c;
    }
    dst[out] = '\0';
}

static void __extract_eir_name(const uint8_t *eir, int eir_len, char *out, size_t out_size)
{
    int idx = 0;
    while (idx < eir_len) {
        uint8_t flen = eir[idx];
        if (flen == 0 || idx + 1 + flen > eir_len) {
            break;
        }
        uint8_t type = eir[idx + 1];
        if (type == BK_BT_EIR_TYPE_CMPL_LOCAL_NAME || type == BK_BT_EIR_TYPE_SHORT_LOCAL_NAME) {
            __copy_utf8(out, out_size, &eir[idx + 2], (size_t)(flen - 1));
            if (type == BK_BT_EIR_TYPE_CMPL_LOCAL_NAME && out[0] != '\0') {
                return;
            }
        }
        idx += 1 + flen;
    }
}

static void __bk_gap_cb(bk_gap_bt_cb_event_t event, bk_bt_gap_cb_param_t *param)
{
    if (param == NULL) {
        return;
    }

    switch (event) {
    case BK_BT_GAP_DISC_STATE_CHANGED_EVT:
        if (sg_gap_cb != NULL) {
            TKL_BT_CLASSIC_GAP_EVT_T evt;
            memset(&evt, 0, sizeof(evt));
            evt.type = (param->disc_st_chg.state == BK_BT_GAP_DISCOVERY_STARTED)
                           ? TKL_BT_CLASSIC_GAP_DISC_STARTED
                           : TKL_BT_CLASSIC_GAP_DISC_STOPPED;
            sg_gap_cb(&evt);
        }
        break;

    case BK_BT_GAP_DISC_RES_EVT:
        if (sg_gap_cb != NULL) {
            TKL_BT_CLASSIC_GAP_EVT_T evt;
            memset(&evt, 0, sizeof(evt));
            evt.type = TKL_BT_CLASSIC_GAP_DISC_RESULT;
            memcpy(evt.bda, param->disc_res.bda, TKL_BT_CLASSIC_BDA_LEN);
            for (int i = 0; i < param->disc_res.num_prop; i++) {
                bk_bt_gap_dev_prop_t *p = &param->disc_res.prop[i];
                if (p->val == NULL || p->len <= 0) {
                    continue;
                }
                if (p->type == BK_BT_GAP_DEV_PROP_BDNAME) {
                    __copy_utf8(evt.name, sizeof(evt.name), (const uint8_t *)p->val, (size_t)p->len);
                } else if (p->type == BK_BT_GAP_DEV_PROP_EIR && evt.name[0] == '\0') {
                    __extract_eir_name((const uint8_t *)p->val, p->len, evt.name, sizeof(evt.name));
                } else if (p->type == BK_BT_GAP_DEV_PROP_RSSI && p->len >= 1) {
                    evt.rssi = *(const int8_t *)p->val;
                    evt.has_rssi = TRUE;
                } else if (p->type == BK_BT_GAP_DEV_PROP_COD && p->len >= 4) {
                    memcpy(&evt.cod, p->val, sizeof(evt.cod));
                }
            }
            sg_gap_cb(&evt);
        }
        break;

    case BK_BT_GAP_READ_REMOTE_NAME_EVT:
        if (sg_gap_cb != NULL && param->read_rmt_name.stat == BK_BT_STATUS_SUCCESS) {
            TKL_BT_CLASSIC_GAP_EVT_T evt;
            memset(&evt, 0, sizeof(evt));
            evt.type = TKL_BT_CLASSIC_GAP_REMOTE_NAME;
            memcpy(evt.bda, param->read_rmt_name.bda, TKL_BT_CLASSIC_BDA_LEN);
            __copy_utf8(evt.name, sizeof(evt.name), param->read_rmt_name.rmt_name,
                        strnlen((const char *)param->read_rmt_name.rmt_name, BK_BT_GAP_MAX_BDNAME_LEN));
            sg_gap_cb(&evt);
        }
        break;

    case BK_BT_GAP_PIN_REQ_EVT: {
        bk_bt_pin_code_t pin;
        memset(pin, 0, sizeof(pin));
        const char *code = (sg_pin_attempt == 0) ? "0000" : "1234";
        memcpy(pin, code, 4);
        bk_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin);
        break;
    }

    case BK_BT_GAP_CFM_REQ_EVT:
        bk_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
        break;

    case BK_BT_GAP_KEY_REQ_EVT:
        bk_bt_gap_ssp_passkey_reply(param->key_req.bda, true, 0);
        break;

    case BK_BT_GAP_LINK_KEY_REQ_EVT:
        if (sg_gap_cb != NULL) {
            TKL_BT_CLASSIC_GAP_EVT_T evt;
            memset(&evt, 0, sizeof(evt));
            evt.type = TKL_BT_CLASSIC_GAP_LINK_KEY_REQ;
            memcpy(evt.bda, param->link_key_req.bda, TKL_BT_CLASSIC_BDA_LEN);
            sg_gap_cb(&evt);
        } else {
            bk_bt_linkkey_storage_t lk;
            memset(&lk, 0, sizeof(lk));
            memcpy(lk.addr, param->link_key_req.bda, TKL_BT_CLASSIC_BDA_LEN);
            bk_bt_gap_linkkey_reply(0, &lk);
        }
        break;

    case BK_BT_GAP_LINK_KEY_NOTIF_EVT:
        if (sg_gap_cb != NULL) {
            TKL_BT_CLASSIC_GAP_EVT_T evt;
            memset(&evt, 0, sizeof(evt));
            evt.type = TKL_BT_CLASSIC_GAP_LINK_KEY_NOTIF;
            memcpy(evt.bda, param->link_key_notif.bda, TKL_BT_CLASSIC_BDA_LEN);
            memcpy(evt.link_key, param->link_key_notif.link_key, TKL_BT_CLASSIC_LINK_KEY_LEN);
            sg_gap_cb(&evt);
        }
        break;

    case BK_BT_GAP_AUTH_CMPL_EVT:
        if (param->auth_cmpl.stat != BK_BT_STATUS_SUCCESS) {
            if (param->auth_cmpl.stat == BK_BT_STATUS_PIN_MISSING ||
                param->auth_cmpl.stat == BK_BT_STATUS_AUTH_FAILURE) {
                sg_pin_attempt = (uint8_t)((sg_pin_attempt + 1) & 1);
            }
        } else {
            sg_pin_attempt = 0;
        }
        if (sg_gap_cb != NULL) {
            TKL_BT_CLASSIC_GAP_EVT_T evt;
            memset(&evt, 0, sizeof(evt));
            evt.type = TKL_BT_CLASSIC_GAP_AUTH_CMPL;
            memcpy(evt.bda, param->auth_cmpl.bda, TKL_BT_CLASSIC_BDA_LEN);
            evt.status = (int32_t)param->auth_cmpl.stat;
            sg_gap_cb(&evt);
        }
        break;

    default:
        break;
    }
}

static uint32_t __bk_bt_event_cb(bt_event_enum_t event, void *param)
{
    if (event == BK_DM_BT_EVENT_INQUIRY_RESULT && param != NULL && sg_gap_cb != NULL) {
        TKL_BT_CLASSIC_GAP_EVT_T evt;
        memset(&evt, 0, sizeof(evt));
        evt.type = TKL_BT_CLASSIC_GAP_DISC_RESULT;
        memcpy(evt.bda, (const uint8_t *)param, TKL_BT_CLASSIC_BDA_LEN);
        sg_gap_cb(&evt);
    }
    return 0;
}

static void __bk_spp_cb(bk_spp_cb_event_t event, bk_spp_cb_param_t *param)
{
    if (param == NULL || sg_spp_cb == NULL) {
        return;
    }

    TKL_BT_CLASSIC_SPP_EVT_T evt;
    memset(&evt, 0, sizeof(evt));

    switch (event) {
    case BK_SPP_INIT_EVT:
        evt.type = TKL_BT_CLASSIC_SPP_INIT_EVT;
        evt.status = (int32_t)param->init.status;
        sg_spp_cb(&evt);
        break;

    case BK_SPP_DISCOVERY_COMP_EVT:
        evt.type = TKL_BT_CLASSIC_SPP_DISCOVERY_EVT;
        evt.status = (int32_t)param->disc_comp.status;
        if (param->disc_comp.scn_num > 0) {
            evt.scn = param->disc_comp.scn[0];
        }
        sg_spp_cb(&evt);
        break;

    case BK_SPP_OPEN_EVT:
        evt.type = TKL_BT_CLASSIC_SPP_OPEN_EVT;
        evt.status = (int32_t)param->open.status;
        evt.handle = param->open.handle;
        sg_spp_cb(&evt);
        break;

    case BK_SPP_CLOSE_EVT:
        evt.type = TKL_BT_CLASSIC_SPP_CLOSE_EVT;
        evt.status = (int32_t)param->close.status;
        evt.handle = param->close.handle;
        sg_spp_cb(&evt);
        break;

    case BK_SPP_DATA_IND_EVT:
        evt.type = TKL_BT_CLASSIC_SPP_DATA_EVT;
        evt.status = (int32_t)param->data_ind.status;
        evt.handle = param->data_ind.handle;
        evt.data = param->data_ind.data;
        evt.len = param->data_ind.len;
        sg_spp_cb(&evt);
        break;

    case BK_SPP_WRITE_EVT:
        evt.type = TKL_BT_CLASSIC_SPP_WRITE_EVT;
        evt.status = (int32_t)param->write.status;
        evt.handle = param->write.handle;
        evt.len = param->write.len;
        sg_spp_cb(&evt);
        break;

    default:
        break;
    }
}

static void __bk_a2dp_cb(bk_a2dp_cb_event_t event, bk_a2dp_cb_param_t *param)
{
    if (param == NULL || sg_a2dp_cb == NULL) {
        return;
    }

    TKL_BT_CLASSIC_A2DP_EVT_T evt;
    memset(&evt, 0, sizeof(evt));

    switch (event) {
    case BK_A2DP_PROF_STATE_EVT:
        if (param->a2dp_prof_stat.action == 0) {
            evt.type = TKL_BT_CLASSIC_A2DP_PROF_READY;
            evt.status = (int32_t)param->a2dp_prof_stat.status;
            sg_a2dp_cb(&evt);
        }
        break;

    case BK_A2DP_AUDIO_SOURCE_CFG_EVT: {
        const bk_a2dp_mcc_t *mcc = &param->audio_source_cfg.mcc;
        evt.type = TKL_BT_CLASSIC_A2DP_CODEC_CFG;
        memcpy(evt.bda, param->audio_source_cfg.remote_bda, TKL_BT_CLASSIC_BDA_LEN);
        evt.sbc_cfg.sample_rate = mcc->cie.sbc_codec.sample_rate;
        switch (mcc->cie.sbc_codec.channel_mode) {
        case 8:  evt.sbc_cfg.channel_mode = 0; evt.sbc_cfg.channels = 1; break;
        case 4:  evt.sbc_cfg.channel_mode = 1; evt.sbc_cfg.channels = 2; break;
        case 2:  evt.sbc_cfg.channel_mode = 2; evt.sbc_cfg.channels = 2; break;
        default: evt.sbc_cfg.channel_mode = 3; evt.sbc_cfg.channels = 2; break;
        }
        evt.sbc_cfg.block_len = mcc->cie.sbc_codec.block_len;
        evt.sbc_cfg.subbands = mcc->cie.sbc_codec.subbands;
        evt.sbc_cfg.alloc_mode = (mcc->cie.sbc_codec.alloc_mode == 2) ? 1 : 0;
        evt.sbc_cfg.bitpool = mcc->cie.sbc_codec.bit_pool;
        evt.sbc_cfg.mtu = param->audio_source_cfg.mtu;
        sg_a2dp_cb(&evt);
        break;
    }

    case BK_A2DP_CONNECTION_STATE_EVT:
        memcpy(evt.bda, param->conn_state.remote_bda, TKL_BT_CLASSIC_BDA_LEN);
        if (param->conn_state.state == BK_A2DP_CONNECTION_STATE_CONNECTED) {
            evt.type = TKL_BT_CLASSIC_A2DP_CONNECTED;
            sg_a2dp_cb(&evt);
        } else if (param->conn_state.state == BK_A2DP_CONNECTION_STATE_DISCONNECTED) {
            evt.type = TKL_BT_CLASSIC_A2DP_DISCONNECTED;
            sg_a2dp_cb(&evt);
        }
        break;

    case BK_A2DP_AUDIO_STATE_EVT:
        memcpy(evt.bda, param->audio_state.remote_bda, TKL_BT_CLASSIC_BDA_LEN);
        evt.type = (param->audio_state.state == BK_A2DP_AUDIO_STATE_STARTED)
                       ? TKL_BT_CLASSIC_A2DP_AUDIO_STARTED
                       : TKL_BT_CLASSIC_A2DP_AUDIO_SUSPENDED;
        sg_a2dp_cb(&evt);
        break;

    case BK_A2DP_MEDIA_CTRL_ACK_EVT:
        if (param->media_ctrl_stat.cmd == BK_A2DP_MEDIA_CTRL_START &&
            param->media_ctrl_stat.status == BK_A2DP_MEDIA_CTRL_ACK_SUCCESS) {
            evt.type = TKL_BT_CLASSIC_A2DP_AUDIO_STARTED;
            sg_a2dp_cb(&evt);
        } else if (param->media_ctrl_stat.cmd == BK_A2DP_MEDIA_CTRL_SUSPEND &&
                   param->media_ctrl_stat.status == BK_A2DP_MEDIA_CTRL_ACK_SUCCESS) {
            evt.type = TKL_BT_CLASSIC_A2DP_AUDIO_SUSPENDED;
            sg_a2dp_cb(&evt);
        }
        break;

    default:
        break;
    }
}

OPERATE_RET tkl_bt_classic_init(const char *local_name, TKL_BT_CLASSIC_GAP_CB_T gap_cb)
{
    sg_gap_cb = gap_cb;
    if (sg_inited) {
        return OPRT_OK;
    }

    /* Re-initialize Ethermind cleanly so the controller receives the full
     * BR/EDR + LE event mask and HCI RX callback after NimBLE BLE provisioning. */
    bk_bluetooth_deinit();
    tkl_system_sleep(250);
    if (bk_bluetooth_init() != BK_OK) {
        return OPRT_COM_ERROR;
    }
    tkl_system_sleep(200);

    bk_bt_gap_register_callback(__bk_gap_cb);
    bk_bt_gap_set_event_callback(__bk_bt_event_cb);

    const char *name = (local_name != NULL && local_name[0] != '\0') ? local_name : "Tuya T5 BT";
    bk_bt_gap_set_local_name((uint8_t *)name, (uint8_t)strlen(name));
    bk_bt_gap_set_visibility(BK_BT_CONNECTABLE, BK_BT_NON_DISCOVERABLE);

    bk_bt_io_cap_t iocap = BK_BT_IO_CAP_NONE;
    bk_bt_gap_set_security_param(BK_BT_SP_IOCAP_MODE, &iocap, sizeof(iocap));
    bk_bt_pin_code_t empty_pin = {0};
    bk_bt_gap_set_pin(BK_BT_PIN_TYPE_VARIABLE, 0, empty_pin);

    /* Enable Inquiry Result with RSSI + EIR (mode 2). */
    (void)BT_hci_write_inquiry_mode(2);

    sg_inited = TRUE;
    return OPRT_OK;
}

OPERATE_RET tkl_bt_classic_deinit(void)
{
    if (!sg_inited) {
        return OPRT_OK;
    }
    tkl_bt_classic_sbc_deinit();
    bk_bluetooth_deinit();
    sg_gap_cb = NULL;
    sg_spp_cb = NULL;
    sg_a2dp_cb = NULL;
    sg_inited = FALSE;
    return OPRT_OK;
}

OPERATE_RET tkl_bt_classic_start_discovery(uint8_t inq_len_units)
{
    if (!sg_inited) {
        return OPRT_INVALID_PARM;
    }
    if (inq_len_units == 0 || inq_len_units > 48) {
        inq_len_units = 6;
    }
    return (bk_bt_gap_start_discovery(BK_BT_INQ_MODE_GENERAL_INQUIRY, inq_len_units, 0) == BK_OK)
               ? OPRT_OK
               : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_cancel_discovery(void)
{
    if (!sg_inited) {
        return OPRT_OK;
    }
    return (bk_bt_gap_cancel_discovery() == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_read_remote_name(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN])
{
    if (!sg_inited || bda == NULL) {
        return OPRT_INVALID_PARM;
    }
    uint8_t addr[TKL_BT_CLASSIC_BDA_LEN];
    memcpy(addr, bda, sizeof(addr));
    return (bk_bt_gap_read_remote_name(addr) == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_linkkey_reply(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN],
                                         BOOL_T        found,
                                         const uint8_t link_key[TKL_BT_CLASSIC_LINK_KEY_LEN])
{
    if (bda == NULL) {
        return OPRT_INVALID_PARM;
    }
    bk_bt_linkkey_storage_t lk;
    memset(&lk, 0, sizeof(lk));
    memcpy(lk.addr, bda, TKL_BT_CLASSIC_BDA_LEN);
    if (found && link_key != NULL) {
        memcpy(lk.link_key, link_key, TKL_BT_CLASSIC_LINK_KEY_LEN);
    }
    return (bk_bt_gap_linkkey_reply(found ? 1 : 0, &lk) == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_set_auto_sniff(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN],
                                          uint32_t      idle_sec)
{
    if (!sg_inited || bda == NULL) {
        return OPRT_INVALID_PARM;
    }
    uint8_t addr[TKL_BT_CLASSIC_BDA_LEN];
    memcpy(addr, bda, sizeof(addr));

    /* Beken validates sniff intervals even when idle_sec == 0 (disable). */
    bk_bt_gap_sniff_config cfg = {
        .sniff_max_interval = 800,
        .sniff_min_interval = 400,
        .sniff_attempt      = 4,
        .sniff_timeout      = 1,
    };
    return (bk_bt_gap_set_auto_sniff_policy(addr, idle_sec, &cfg) == BK_OK)
               ? OPRT_OK
               : OPRT_COM_ERROR;
}

/* ---- SPP Client ---- */

OPERATE_RET tkl_bt_classic_spp_init(TKL_BT_CLASSIC_SPP_CB_T spp_cb)
{
    if (!sg_inited) {
        return OPRT_INVALID_PARM;
    }
    sg_spp_cb = spp_cb;
    bk_spp_register_callback(__bk_spp_cb);
    return (bk_spp_init() == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_spp_deinit(void)
{
    sg_spp_cb = NULL;
    return (bk_spp_deinit() == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_spp_discover(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN])
{
    if (!sg_inited || bda == NULL) {
        return OPRT_INVALID_PARM;
    }
    uint8_t addr[TKL_BT_CLASSIC_BDA_LEN];
    memcpy(addr, bda, sizeof(addr));
    return (bk_spp_start_discovery(addr) == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_spp_connect(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN], uint8_t scn)
{
    if (!sg_inited || bda == NULL) {
        return OPRT_INVALID_PARM;
    }
    uint8_t addr[TKL_BT_CLASSIC_BDA_LEN];
    memcpy(addr, bda, sizeof(addr));
    return (bk_spp_connect(BK_SPP_ROLE_MASTER, scn, addr) == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_spp_disconnect(uint32_t handle)
{
    if (!sg_inited) {
        return OPRT_INVALID_PARM;
    }
    return (bk_spp_disconnect(handle) == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_spp_write(uint32_t handle, const uint8_t *data, uint16_t len)
{
    if (!sg_inited || data == NULL || len == 0) {
        return OPRT_INVALID_PARM;
    }
    return (bk_spp_write(handle, (int)len, (uint8_t *)data) == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

/* ---- A2DP Source + SBC Encoder ---- */

OPERATE_RET tkl_bt_classic_a2dp_src_init(TKL_BT_CLASSIC_A2DP_SRC_CB_T a2dp_cb)
{
    if (!sg_inited) {
        return OPRT_INVALID_PARM;
    }
    sg_a2dp_cb = a2dp_cb;
    bk_bt_a2dp_register_callback(__bk_a2dp_cb);
    return (bk_bt_a2dp_source_init() == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_a2dp_src_deinit(void)
{
    sg_a2dp_cb = NULL;
    tkl_bt_classic_sbc_deinit();
    return (bk_bt_a2dp_source_deinit() == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_a2dp_src_connect(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN])
{
    if (!sg_inited || bda == NULL) {
        return OPRT_INVALID_PARM;
    }
    uint8_t addr[TKL_BT_CLASSIC_BDA_LEN];
    memcpy(addr, bda, sizeof(addr));
    return (bk_bt_a2dp_source_connect(addr) == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_a2dp_src_disconnect(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN])
{
    if (!sg_inited || bda == NULL) {
        return OPRT_INVALID_PARM;
    }
    uint8_t addr[TKL_BT_CLASSIC_BDA_LEN];
    memcpy(addr, bda, sizeof(addr));
    return (bk_bt_a2dp_source_disconnect(addr) == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_a2dp_src_start(void)
{
    if (!sg_inited) {
        return OPRT_INVALID_PARM;
    }
    return (bk_a2dp_media_ctrl(BK_A2DP_MEDIA_CTRL_START) == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_a2dp_src_suspend(void)
{
    if (!sg_inited) {
        return OPRT_INVALID_PARM;
    }
    return (bk_a2dp_media_ctrl(BK_A2DP_MEDIA_CTRL_SUSPEND) == BK_OK) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_a2dp_src_write_sbc(uint8_t frame_count, const uint8_t *data, uint16_t len)
{
    if (!sg_inited || data == NULL || len == 0 || frame_count == 0) {
        return OPRT_INVALID_PARM;
    }
    uint16_t ret = appl_a2dp_media_write_with_sbc_frame_head(frame_count, (uint8_t *)data, len);
    return (ret == 0) ? OPRT_OK : OPRT_COM_ERROR;
}

OPERATE_RET tkl_bt_classic_sbc_configure(const TKL_BT_CLASSIC_SBC_CFG_T *cfg, uint32_t *out_pcm_samples)
{
    if (cfg == NULL) {
        return OPRT_INVALID_PARM;
    }
    if (sg_sbc_ctx == NULL) {
        sg_sbc_ctx = (SbcEncoderContext *)tkl_system_psram_malloc(sizeof(SbcEncoderContext));
        if (sg_sbc_ctx == NULL) {
            sg_sbc_ctx = (SbcEncoderContext *)tkl_system_malloc(sizeof(SbcEncoderContext));
        }
        if (sg_sbc_ctx == NULL) {
            return OPRT_MALLOC_FAILED;
        }
    }

    uint32_t rate = cfg->sample_rate;
    if (rate != 16000 && rate != 32000 && rate != 44100 && rate != 48000) {
        rate = 44100;
    }
    uint8_t channels = (cfg->channels == 1) ? 1 : 2;
    uint8_t bitpool = (cfg->bitpool >= 2 && cfg->bitpool <= 53) ? cfg->bitpool : 35;
    uint8_t ch_mode = (cfg->channel_mode <= 3) ? cfg->channel_mode : 3;
    uint8_t alloc_mode = (cfg->alloc_mode == 1) ? 1 : 0;
    uint8_t subband = (cfg->subbands == 4) ? 0 : 1;
    uint8_t block_mode = 3;
    switch (cfg->block_len) {
    case 4:  block_mode = 0; break;
    case 8:  block_mode = 1; break;
    case 12: block_mode = 2; break;
    default: block_mode = 3; break;
    }
    uint8_t rate_idx = 2;
    switch (rate) {
    case 16000: rate_idx = 0; break;
    case 32000: rate_idx = 1; break;
    case 48000: rate_idx = 3; break;
    default:    rate_idx = 2; break;
    }

    memset(sg_sbc_ctx, 0, sizeof(*sg_sbc_ctx));
    sbc_encoder_init(sg_sbc_ctx, (int32_t)rate, (int32_t)channels);
    sbc_encoder_ctrl(sg_sbc_ctx, SBC_ENCODER_CTRL_CMD_SET_ALLOCATION_METHOD, alloc_mode);
    sbc_encoder_ctrl(sg_sbc_ctx, SBC_ENCODER_CTRL_CMD_SET_BITPOOL, bitpool);
    sbc_encoder_ctrl(sg_sbc_ctx, SBC_ENCODER_CTRL_CMD_SET_BLOCK_MODE, block_mode);
    sbc_encoder_ctrl(sg_sbc_ctx, SBC_ENCODER_CTRL_CMD_SET_CHANNEL_MODE, ch_mode);
    sbc_encoder_ctrl(sg_sbc_ctx, SBC_ENCODER_CTRL_CMD_SET_SAMPLE_RATE_INDEX, rate_idx);
    sbc_encoder_ctrl(sg_sbc_ctx, SBC_ENCODER_CTRL_CMD_SET_SUBBAND_MODE, subband);

    if (out_pcm_samples != NULL) {
        *out_pcm_samples = (sg_sbc_ctx->pcm_length > 0 && sg_sbc_ctx->pcm_length <= 128)
                               ? (uint32_t)sg_sbc_ctx->pcm_length
                               : 128u;
    }
    return OPRT_OK;
}

int32_t tkl_bt_classic_sbc_encode(const int16_t *pcm_in, uint8_t *sbc_out, uint32_t out_max_len)
{
    if (sg_sbc_ctx == NULL || pcm_in == NULL || sbc_out == NULL || out_max_len == 0) {
        return -1;
    }
    int32_t enc_len = sbc_encoder_encode(sg_sbc_ctx, pcm_in);
    if (enc_len <= 0 || (uint32_t)enc_len > out_max_len) {
        return -1;
    }
    memcpy(sbc_out, sg_sbc_ctx->stream, (size_t)enc_len);
    return enc_len;
}

void tkl_bt_classic_sbc_deinit(void)
{
    if (sg_sbc_ctx != NULL) {
        tkl_system_psram_free(sg_sbc_ctx);
        sg_sbc_ctx = NULL;
    }
}

#else /* !CONFIG_BT */

OPERATE_RET tkl_bt_classic_init(const char *local_name, TKL_BT_CLASSIC_GAP_CB_T gap_cb)
{
    (void)local_name;
    (void)gap_cb;
    return OPRT_NOT_SUPPORTED;
}
OPERATE_RET tkl_bt_classic_deinit(void) { return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_start_discovery(uint8_t inq_len_units) { (void)inq_len_units; return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_cancel_discovery(void) { return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_read_remote_name(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN]) { (void)bda; return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_linkkey_reply(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN], BOOL_T found, const uint8_t link_key[TKL_BT_CLASSIC_LINK_KEY_LEN])
{
    (void)bda; (void)found; (void)link_key;
    return OPRT_NOT_SUPPORTED;
}
OPERATE_RET tkl_bt_classic_set_auto_sniff(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN], uint32_t idle_sec)
{
    (void)bda; (void)idle_sec;
    return OPRT_NOT_SUPPORTED;
}
OPERATE_RET tkl_bt_classic_spp_init(TKL_BT_CLASSIC_SPP_CB_T spp_cb) { (void)spp_cb; return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_spp_deinit(void) { return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_spp_discover(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN]) { (void)bda; return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_spp_connect(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN], uint8_t scn) { (void)bda; (void)scn; return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_spp_disconnect(uint32_t handle) { (void)handle; return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_spp_write(uint32_t handle, const uint8_t *data, uint16_t len) { (void)handle; (void)data; (void)len; return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_a2dp_src_init(TKL_BT_CLASSIC_A2DP_SRC_CB_T a2dp_cb) { (void)a2dp_cb; return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_a2dp_src_deinit(void) { return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_a2dp_src_connect(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN]) { (void)bda; return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_a2dp_src_disconnect(const uint8_t bda[TKL_BT_CLASSIC_BDA_LEN]) { (void)bda; return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_a2dp_src_start(void) { return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_a2dp_src_suspend(void) { return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_a2dp_src_write_sbc(uint8_t frame_count, const uint8_t *data, uint16_t len) { (void)frame_count; (void)data; (void)len; return OPRT_NOT_SUPPORTED; }
OPERATE_RET tkl_bt_classic_sbc_configure(const TKL_BT_CLASSIC_SBC_CFG_T *cfg, uint32_t *out_pcm_samples) { (void)cfg; (void)out_pcm_samples; return OPRT_NOT_SUPPORTED; }
int32_t     tkl_bt_classic_sbc_encode(const int16_t *pcm_in, uint8_t *sbc_out, uint32_t out_max_len) { (void)pcm_in; (void)sbc_out; (void)out_max_len; return -1; }
void        tkl_bt_classic_sbc_deinit(void) {}

#endif /* CONFIG_BT */
