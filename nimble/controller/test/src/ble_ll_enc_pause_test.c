/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

/*
 * LL_PAUSE_ENC_RSP handling.
 *
 * PDUs from the peer enter through ble_ll_conn_rx_data_pdu(), the function
 * the LL task calls for every received data channel PDU, so the encryption
 * PDU filter, the control PDU dispatcher and the handlers all run as for a
 * PDU received over the air. The only modelled step is transmission: the
 * PDU the LL queued is taken from the TX queue, the side effects
 * ble_ll_conn_tx_pdu() has for it are applied (test_tx()), and the peer
 * acknowledging it is ble_ll_ctrl_tx_done(), as called by
 * ble_ll_conn_rx_isr_end().
 */

#include <stdint.h>
#include <string.h>
#include <os/os_mbuf.h>
#include <nimble/ble.h>
#include <testutil/testutil.h>
#include <controller/ble_ll.h>
#include <controller/ble_ll_conn.h>
#include <controller/ble_ll_ctrl.h>
#include <controller/ble_ll_sched.h>
#include <controller/ble_ll_tmr.h>
#include <controller/ble_phy.h>
#include "ble_ll_conn_priv.h"

#define TEST_CONN_ITVL    (0x0028)
#define TEST_CONN_TIMEOUT (0x0100)
#define TEST_EVENT_CNTR   (10)

static struct ble_ll_conn_sm *
test_conn_create(uint8_t role, uint8_t enc_state)
{
    struct ble_ll_conn_sm *connsm;

    connsm = ble_ll_conn_sm_get();
    TEST_ASSERT_FATAL(connsm != NULL);

    connsm->conn_role = role;
    ble_ll_conn_sm_new(connsm);

    connsm->conn_state = BLE_LL_CONN_STATE_ESTABLISHED;
    connsm->conn_itvl = TEST_CONN_ITVL;
    ble_ll_conn_itvl_to_ticks(connsm->conn_itvl, &connsm->conn_itvl_ticks,
                              &connsm->conn_itvl_usecs);
    connsm->periph_latency = 0;
    connsm->supervision_tmo = TEST_CONN_TIMEOUT;
    connsm->event_cntr = TEST_EVENT_CNTR;
#if MYNEWT_VAL(BLE_LL_CFG_FEAT_LL_ENHANCED_CONN_UPDATE)
    connsm->subrate_base_event = TEST_EVENT_CNTR;
#endif
    memset(connsm->chan_map, 0xff, BLE_LL_CHAN_MAP_LEN - 1);
    connsm->chan_map[BLE_LL_CHAN_MAP_LEN - 1] = 0x1f;
    connsm->chan_map_used = BLE_PHY_NUM_DATA_CHANS;
    connsm->hop_inc = 5;
    connsm->anchor_point = ble_ll_tmr_get();
    connsm->anchor_point_usecs = 0;
    connsm->last_rxd_pdu_cputime = connsm->anchor_point;

    connsm->enc_data.enc_state = enc_state;
    if (enc_state == CONN_ENC_S_ENCRYPTED) {
        connsm->flags.encrypted = 1;
        connsm->enc_data.tx_encrypted = 1;
    }

    return connsm;
}

/* Data channel PDU from the peer, new SN, CRC (and MIC, if any) ok */
static void
test_rx_air(struct ble_ll_conn_sm *connsm, uint8_t llid, const uint8_t *pyld,
            uint8_t len)
{
    struct ble_mbuf_hdr *hdr;
    struct os_mbuf *om;
    uint8_t sn;

    om = os_msys_get_pkthdr(BLE_LL_CTRL_MAX_PDU_LEN + BLE_LL_PDU_HDR_LEN,
                            sizeof(struct ble_mbuf_hdr));
    TEST_ASSERT_FATAL(om != NULL);

    hdr = BLE_MBUF_HDR_PTR(om);
    memset(hdr, 0, sizeof(*hdr));
    hdr->rxinfo.flags = BLE_MBUF_HDR_F_CRC_OK;
    hdr->rxinfo.handle = connsm->conn_handle;

    sn = (connsm->last_rxd_sn == 0) ? BLE_LL_DATA_HDR_SN_MASK : 0;

    om->om_data[0] = llid | sn;
    om->om_data[1] = len;
    if (len) {
        memcpy(&om->om_data[2], pyld, len);
    }
    om->om_len = BLE_LL_PDU_HDR_LEN + len;
    OS_MBUF_PKTHDR(om)->omp_len = om->om_len;

    ble_ll_conn_rx_data_pdu(om, hdr);
}

static void
test_rx_ctrl_air(struct ble_ll_conn_sm *connsm, uint8_t opcode)
{
    test_rx_air(connsm, BLE_LL_LLID_CTRL, &opcode, 1);
}

/* Opcode of the next control PDU the LL transmits, 0xff if none */
static uint8_t
test_txq_peek(struct ble_ll_conn_sm *connsm)
{
    struct os_mbuf_pkthdr *pkthdr;
    struct os_mbuf *om;

    pkthdr = STAILQ_FIRST(&connsm->conn_txq);
    if (!pkthdr) {
        return 0xff;
    }
    om = OS_MBUF_PKTHDR_TO_MBUF(pkthdr);

    return om->om_data[0];
}

/*
 * Transmit the next PDU of the TX queue and have the peer acknowledge it.
 * For LL_PAUSE_ENC_RSP sent by the central, ble_ll_conn_tx_pdu() turns
 * encryption off when the PDU is transmitted (ble_ll_conn.c, PAUSE_ENC_RSP
 * case); that is replicated here.
 */
static uint8_t
test_tx(struct ble_ll_conn_sm *connsm)
{
    struct os_mbuf_pkthdr *pkthdr;
    struct os_mbuf *om;
    uint8_t opcode;

    pkthdr = STAILQ_FIRST(&connsm->conn_txq);
    TEST_ASSERT_FATAL(pkthdr != NULL);
    STAILQ_REMOVE_HEAD(&connsm->conn_txq, omp_next);
    om = OS_MBUF_PKTHDR_TO_MBUF(pkthdr);
    opcode = om->om_data[0];

    if ((opcode == BLE_LL_CTRL_PAUSE_ENC_RSP) &&
        (connsm->conn_role == BLE_LL_CONN_ROLE_CENTRAL)) {
        connsm->flags.encrypted = 0;
        connsm->enc_data.enc_state = CONN_ENC_S_PAUSED;
        connsm->enc_data.tx_encrypted = 0;
        ble_phy_encrypt_disable();
    }

    ble_ll_ctrl_tx_done(om, connsm);

    return opcode;
}

static void
test_conn_event_end(struct ble_ll_conn_sm *connsm)
{
    ble_npl_event_run(&connsm->conn_ev_end);

    /* Next connection event is scheduled, drop it as it is not run here */
    ble_ll_sched_rmv_elem(&connsm->conn_sch);
}

/*
 * Peer sends LL_PAUSE_ENC_RSP that no encryption procedure asked for,
 * then acknowledges whatever we answered, then the connection event ends.
 *
 * The central shall not answer with LL_PAUSE_ENC_RSP and shall not schedule
 * an encryption restart, as no encryption procedure is in progress. The
 * flag is cleared before the connection event ends, so that the remaining
 * checks still run if it was set.
 */
static void
test_central_unsolicited_pause_enc_rsp(uint8_t enc_state)
{
    struct ble_ll_conn_sm *connsm;
    uint8_t opcode;

    connsm = test_conn_create(BLE_LL_CONN_ROLE_CENTRAL, enc_state);
    TEST_ASSERT_FATAL(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_IDLE);

    test_rx_ctrl_air(connsm, BLE_LL_CTRL_PAUSE_ENC_RSP);

    opcode = test_tx(connsm);
    TEST_ASSERT(opcode == BLE_LL_CTRL_UNKNOWN_RSP,
                "unsolicited LL_PAUSE_ENC_RSP answered with opcode 0x%02x",
                opcode);

    TEST_ASSERT(!connsm->flags.pending_encrypt_restart,
                "encryption restart scheduled without encryption procedure "
                "(cur_ctrl_proc %d)", connsm->cur_ctrl_proc);
    connsm->flags.pending_encrypt_restart = 0;

    if (enc_state == CONN_ENC_S_ENCRYPTED) {
        TEST_ASSERT(connsm->flags.encrypted,
                    "link encryption turned off by peer");
    }

    test_conn_event_end(connsm);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_IDLE);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

TEST_CASE_SELF(test_ll_enc_pause_central_unsolicited_rsp_unencrypted)
{
    test_central_unsolicited_pause_enc_rsp(CONN_ENC_S_UNENCRYPTED);
}

TEST_CASE_SELF(test_ll_enc_pause_central_unsolicited_rsp_encrypted)
{
    test_central_unsolicited_pause_enc_rsp(CONN_ENC_S_ENCRYPTED);
}

/*
 * Central starts encryption on an unencrypted link and peer answers its
 * LL_ENC_REQ with LL_PAUSE_ENC_RSP. No pause was requested, so the central
 * shall not answer with LL_PAUSE_ENC_RSP and shall not restart encryption.
 */
TEST_CASE_SELF(test_ll_enc_pause_central_rsp_during_enc_start)
{
    struct ble_ll_conn_sm *connsm;
    uint8_t opcode;

    connsm = test_conn_create(BLE_LL_CONN_ROLE_CENTRAL, CONN_ENC_S_UNENCRYPTED);

    ble_ll_ctrl_proc_start(connsm, BLE_LL_CTRL_PROC_ENCRYPT);
    TEST_ASSERT_FATAL(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_ENCRYPT);
    TEST_ASSERT_FATAL(test_tx(connsm) == BLE_LL_CTRL_ENC_REQ);

    test_rx_ctrl_air(connsm, BLE_LL_CTRL_PAUSE_ENC_RSP);

    opcode = test_txq_peek(connsm);
    TEST_ASSERT(opcode == BLE_LL_CTRL_UNKNOWN_RSP,
                "LL_PAUSE_ENC_RSP during encryption start answered with "
                "opcode 0x%02x", opcode);
    if (opcode != 0xff) {
        test_tx(connsm);
    }
    TEST_ASSERT(!connsm->flags.pending_encrypt_restart);
    connsm->flags.pending_encrypt_restart = 0;

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

/*
 * Regression: key refresh initiated by the central (encryption pause and
 * restart) still works. Central sends LL_PAUSE_ENC_REQ, peripheral answers
 * with LL_PAUSE_ENC_RSP, central answers with LL_PAUSE_ENC_RSP and restarts
 * encryption with LL_ENC_REQ after the connection event.
 */
TEST_CASE_SELF(test_ll_enc_pause_central_key_refresh)
{
    struct ble_ll_conn_sm *connsm;

    connsm = test_conn_create(BLE_LL_CONN_ROLE_CENTRAL, CONN_ENC_S_ENCRYPTED);

    ble_ll_ctrl_proc_start(connsm, BLE_LL_CTRL_PROC_ENCRYPT);
    TEST_ASSERT_FATAL(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_ENCRYPT);
    TEST_ASSERT_FATAL(test_tx(connsm) == BLE_LL_CTRL_PAUSE_ENC_REQ);

    test_rx_ctrl_air(connsm, BLE_LL_CTRL_PAUSE_ENC_RSP);
    TEST_ASSERT_FATAL(test_txq_peek(connsm) == BLE_LL_CTRL_PAUSE_ENC_RSP);
    test_tx(connsm);
    TEST_ASSERT(connsm->flags.pending_encrypt_restart);
    TEST_ASSERT(connsm->enc_data.enc_state == CONN_ENC_S_PAUSED);

    test_conn_event_end(connsm);
    TEST_ASSERT(!connsm->flags.pending_encrypt_restart);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_ENCRYPT);
    TEST_ASSERT(test_txq_peek(connsm) == BLE_LL_CTRL_ENC_REQ);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

/*
 * Key refresh, peer sends another PDU right after LL_PAUSE_ENC_RSP, before
 * our LL_PAUSE_ENC_RSP is transmitted. No PDU is expected at this point so
 * connection shall be terminated. In particular LL_REJECT_IND_EXT shall not
 * end encryption procedure while our LL_PAUSE_ENC_RSP is still queued, as it
 * would schedule encryption restart without procedure in progress.
 */
static void
test_central_pdu_after_pause_enc_rsp(const uint8_t *pyld, uint8_t len)
{
    struct ble_ll_conn_sm *connsm;
    uint16_t handle;

    connsm = test_conn_create(BLE_LL_CONN_ROLE_CENTRAL, CONN_ENC_S_ENCRYPTED);
    handle = connsm->conn_handle;

    ble_ll_ctrl_proc_start(connsm, BLE_LL_CTRL_PROC_ENCRYPT);
    TEST_ASSERT_FATAL(test_tx(connsm) == BLE_LL_CTRL_PAUSE_ENC_REQ);

    test_rx_ctrl_air(connsm, BLE_LL_CTRL_PAUSE_ENC_RSP);
    TEST_ASSERT_FATAL(test_txq_peek(connsm) == BLE_LL_CTRL_PAUSE_ENC_RSP);

    test_rx_air(connsm, BLE_LL_LLID_CTRL, pyld, len);

    TEST_ASSERT(ble_ll_conn_find_by_handle(handle) == NULL,
                "connection not terminated, cur_ctrl_proc %d enc_state %d",
                connsm->cur_ctrl_proc, connsm->enc_data.enc_state);

    if (ble_ll_conn_find_by_handle(handle)) {
        test_tx(connsm);
        test_conn_event_end(connsm);
        ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
    }
}

TEST_CASE_SELF(test_ll_enc_pause_central_dup_rsp)
{
    const uint8_t pdu[] = { BLE_LL_CTRL_PAUSE_ENC_RSP };

    test_central_pdu_after_pause_enc_rsp(pdu, sizeof(pdu));
}

TEST_CASE_SELF(test_ll_enc_pause_central_reject_after_rsp)
{
    const uint8_t pdu[] = { BLE_LL_CTRL_REJECT_IND_EXT, BLE_LL_CTRL_ENC_REQ,
                            BLE_ERR_PINKEY_MISSING };

    test_central_pdu_after_pause_enc_rsp(pdu, sizeof(pdu));
}

/* Peripheral rejects unsolicited LL_PAUSE_ENC_RSP (already the case) */
TEST_CASE_SELF(test_ll_enc_pause_periph_unsolicited_rsp)
{
    struct ble_ll_conn_sm *connsm;

    connsm = test_conn_create(BLE_LL_CONN_ROLE_PERIPHERAL,
                              CONN_ENC_S_UNENCRYPTED);

    test_rx_ctrl_air(connsm, BLE_LL_CTRL_PAUSE_ENC_RSP);
    TEST_ASSERT(test_tx(connsm) == BLE_LL_CTRL_UNKNOWN_RSP);
    TEST_ASSERT(connsm->enc_data.enc_state == CONN_ENC_S_UNENCRYPTED);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

TEST_SUITE(ble_ll_enc_pause_test_suite)
{
    test_ll_enc_pause_central_key_refresh();
    test_ll_enc_pause_periph_unsolicited_rsp();
    test_ll_enc_pause_central_dup_rsp();
    test_ll_enc_pause_central_reject_after_rsp();
    test_ll_enc_pause_central_rsp_during_enc_start();
    test_ll_enc_pause_central_unsolicited_rsp_unencrypted();
    test_ll_enc_pause_central_unsolicited_rsp_encrypted();
}
