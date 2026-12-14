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

#include <stdint.h>
#include <string.h>
#include <os/os_mbuf.h>
#include <nimble/ble.h>
#include <nimble/hci_common.h>
#include <testutil/testutil.h>
#include <controller/ble_ll.h>
#include <controller/ble_ll_conn.h>
#include <controller/ble_ll_ctrl.h>
#include <controller/ble_ll_sched.h>
#include <controller/ble_ll_tmr.h>
#include "ble_ll_conn_priv.h"

#if MYNEWT_VAL(BLE_LL_ROLE_PERIPHERAL)

#define TEST_CONN_ITVL    (0x0028)
#define TEST_CONN_TIMEOUT (0x0100)
#define TEST_EVENT_CNTR   (10)

static struct ble_ll_conn_sm *
test_periph_conn_create(void)
{
    struct ble_ll_conn_sm *connsm;

    connsm = ble_ll_conn_sm_get();
    TEST_ASSERT_FATAL(connsm != NULL);

    connsm->conn_role = BLE_LL_CONN_ROLE_PERIPHERAL;
    ble_ll_conn_sm_new(connsm);

    connsm->conn_state = BLE_LL_CONN_STATE_ESTABLISHED;
    connsm->conn_features |= BLE_LL_FEAT_CONN_PARM_REQ;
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

    return connsm;
}

static void
test_rx_ctrl_pdu(struct ble_ll_conn_sm *connsm, uint8_t opcode,
                 const uint8_t *data, uint8_t len)
{
    struct os_mbuf *om;
    uint8_t *dptr;

    om = os_msys_get_pkthdr(BLE_LL_CTRL_MAX_PDU_LEN, sizeof(struct ble_mbuf_hdr));
    TEST_ASSERT_FATAL(om != NULL);

    dptr = om->om_data;
    dptr[0] = BLE_LL_LLID_CTRL;
    dptr[1] = len + 1;
    dptr[2] = opcode;
    memcpy(&dptr[3], data, len);
    om->om_len = BLE_LL_PDU_HDR_LEN + 1 + len;
    OS_MBUF_PKTHDR(om)->omp_len = om->om_len;

    ble_ll_ctrl_rx_pdu(connsm, om);
}

static void
test_rx_conn_update_ind(struct ble_ll_conn_sm *connsm, uint16_t interval, uint16_t instant)
{
    uint8_t data[BLE_LL_CTRL_CONN_UPD_REQ_LEN];

    data[0] = 1;           /* WinSize */
    put_le16(&data[1], 0); /* WinOffset */
    put_le16(&data[3], interval);
    put_le16(&data[5], 0); /* Latency */
    put_le16(&data[7], TEST_CONN_TIMEOUT);
    put_le16(&data[9], instant);

    test_rx_ctrl_pdu(connsm, BLE_LL_CTRL_CONN_UPDATE_IND, data, sizeof(data));
}

static void
test_rx_chan_map_ind(struct ble_ll_conn_sm *connsm, uint16_t instant)
{
    uint8_t data[BLE_LL_CTRL_CHAN_MAP_LEN];

    memset(data, 0xff, BLE_LL_CHAN_MAP_LEN - 1);
    data[BLE_LL_CHAN_MAP_LEN - 1] = 0x1e;
    put_le16(&data[BLE_LL_CHAN_MAP_LEN], instant);

    test_rx_ctrl_pdu(connsm, BLE_LL_CTRL_CHANNEL_MAP_REQ, data, sizeof(data));
}

static void
test_rx_reject_ext_ind(struct ble_ll_conn_sm *connsm, uint8_t rej_opcode, uint8_t err)
{
    uint8_t data[BLE_LL_CTRL_REJECT_IND_EXT_LEN];

    data[0] = rej_opcode;
    data[1] = err;

    test_rx_ctrl_pdu(connsm, BLE_LL_CTRL_REJECT_IND_EXT, data, sizeof(data));
}

static int
test_hci_conn_update(struct ble_ll_conn_sm *connsm, uint16_t interval)
{
    struct ble_hci_le_conn_update_cp cmd = {
        .conn_handle = htole16(connsm->conn_handle),
        .conn_itvl_min = htole16(interval),
        .conn_itvl_max = htole16(interval),
        .conn_latency = htole16(0),
        .supervision_timeout = htole16(TEST_CONN_TIMEOUT),
        .min_ce_len = htole16(0),
        .max_ce_len = htole16(0),
    };

    return ble_ll_conn_hci_update((uint8_t *)&cmd, sizeof(cmd));
}

static void
test_conn_event_end(struct ble_ll_conn_sm *connsm)
{
    ble_npl_event_run(&connsm->conn_ev_end);

    /* Next connection event is scheduled, drop it as it is not run here */
    ble_ll_sched_rmv_elem(&connsm->conn_sch);
}

/*
 * Peripheral host requests new connection parameters while a channel map
 * update is pending. The request is sent once the instant has passed.
 */
TEST_CASE_SELF(test_ll_conn_param_req_deferred_by_chan_map)
{
    struct ble_ll_conn_sm *connsm;
    int rc;

    connsm = test_periph_conn_create();

    test_rx_chan_map_ind(connsm, TEST_EVENT_CNTR + 1);
    TEST_ASSERT_FATAL(connsm->flags.chanmap_update_sched);

    rc = test_hci_conn_update(connsm, 0x0050);
    TEST_ASSERT_FATAL(rc == 0);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_IDLE);
    TEST_ASSERT(IS_PENDING_CTRL_PROC(connsm, BLE_LL_CTRL_PROC_CONN_PARAM_REQ));

    /* End of connection event, next one is at the instant */
    test_conn_event_end(connsm);
    TEST_ASSERT(!connsm->flags.chanmap_update_sched);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_CONN_PARAM_REQ);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

/*
 * Peripheral host requests new connection parameters while a connection
 * update initiated by the central is pending. The request is rejected until
 * completion of the central's update was reported, so that the host does
 * not take it as completion of its request.
 */
TEST_CASE_SELF(test_ll_conn_param_req_rejected_by_conn_update)
{
    struct ble_ll_conn_sm *connsm;
    int rc;

    connsm = test_periph_conn_create();

    test_rx_conn_update_ind(connsm, 0x0030, TEST_EVENT_CNTR + 1);
    TEST_ASSERT_FATAL(connsm->flags.conn_update_sched);

    rc = test_hci_conn_update(connsm, 0x0050);
    TEST_ASSERT(rc == BLE_ERR_LMP_COLLISION);

    /* End of connection event, next one is at the instant */
    test_conn_event_end(connsm);
    TEST_ASSERT(connsm->conn_itvl == 0x0030);
    TEST_ASSERT(connsm->flags.conn_update_host_w4event);

    rc = test_hci_conn_update(connsm, 0x0050);
    TEST_ASSERT(rc == BLE_ERR_LMP_COLLISION);

    /* Completion of central's update is reported, request is accepted */
    test_conn_event_end(connsm);
    TEST_ASSERT(!connsm->flags.conn_update_host_w4event);

    rc = test_hci_conn_update(connsm, 0x0050);
    TEST_ASSERT(rc == 0);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_CONN_PARAM_REQ);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

/*
 * Central schedules a connection update while the peripheral's request waits
 * for a channel map update instant. The request fails when the central's
 * update is applied instead of being taken as completed by it.
 */
TEST_CASE_SELF(test_ll_conn_param_req_cancelled_by_conn_update)
{
    struct ble_ll_conn_sm *connsm;
    int rc;

    connsm = test_periph_conn_create();

    test_rx_chan_map_ind(connsm, TEST_EVENT_CNTR + 2);
    rc = test_hci_conn_update(connsm, 0x0050);
    TEST_ASSERT_FATAL(rc == 0);
    TEST_ASSERT(IS_PENDING_CTRL_PROC(connsm, BLE_LL_CTRL_PROC_CONN_PARAM_REQ));

    test_rx_conn_update_ind(connsm, 0x0030, TEST_EVENT_CNTR + 1);

    /* Central's update is applied, deferred request fails */
    test_conn_event_end(connsm);
    TEST_ASSERT(connsm->conn_itvl == 0x0030);
    TEST_ASSERT(!IS_PENDING_CTRL_PROC(connsm, BLE_LL_CTRL_PROC_CONN_PARAM_REQ));
    TEST_ASSERT(!connsm->flags.conn_update_host_initd);

    /* Channel map instant passes, nothing is started */
    test_conn_event_end(connsm);
    TEST_ASSERT(!connsm->flags.chanmap_update_sched);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_IDLE);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

/*
 * Central rejects the request with Different Transaction Collision because
 * of its connection update. The request is not retried since completion of
 * the central's update is reported to the host.
 */
TEST_CASE_SELF(test_ll_conn_param_req_no_retry_on_conn_update)
{
    struct ble_ll_conn_sm *connsm;
    int rc;

    connsm = test_periph_conn_create();

    rc = test_hci_conn_update(connsm, 0x0050);
    TEST_ASSERT_FATAL(rc == 0);
    TEST_ASSERT_FATAL(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_CONN_PARAM_REQ);

    test_rx_conn_update_ind(connsm, 0x0030, TEST_EVENT_CNTR + 1);
    test_rx_reject_ext_ind(connsm, BLE_LL_CTRL_CONN_PARM_REQ, BLE_ERR_DIFF_TRANS_COLL);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_IDLE);
    TEST_ASSERT(!IS_PENDING_CTRL_PROC(connsm, BLE_LL_CTRL_PROC_CONN_PARAM_REQ));

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

/*
 * Central keeps rejecting the connection parameters request with Different
 * Transaction Collision because of its channel map updates. The request is
 * retried after each instant and fails after the retries are exhausted.
 */
TEST_CASE_SELF(test_ll_conn_param_req_retry_limit)
{
    struct ble_ll_conn_sm *connsm;
    int rc;
    int i;

    connsm = test_periph_conn_create();

    rc = test_hci_conn_update(connsm, 0x0050);
    TEST_ASSERT_FATAL(rc == 0);
    TEST_ASSERT_FATAL(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_CONN_PARAM_REQ);

    for (i = 0; i < BLE_LL_CTRL_CONN_PARAM_REQ_RETRIES_MAX; i++) {
        test_rx_chan_map_ind(connsm, connsm->event_cntr + 1);
        test_rx_reject_ext_ind(connsm, BLE_LL_CTRL_CONN_PARM_REQ,
                               BLE_ERR_DIFF_TRANS_COLL);
        TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_IDLE);
        TEST_ASSERT(IS_PENDING_CTRL_PROC(connsm, BLE_LL_CTRL_PROC_CONN_PARAM_REQ));

        /* Request is sent again once the instant has passed */
        test_conn_event_end(connsm);
        TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_CONN_PARAM_REQ);
    }

    test_rx_chan_map_ind(connsm, connsm->event_cntr + 1);
    test_rx_reject_ext_ind(connsm, BLE_LL_CTRL_CONN_PARM_REQ, BLE_ERR_DIFF_TRANS_COLL);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_IDLE);
    TEST_ASSERT(!IS_PENDING_CTRL_PROC(connsm, BLE_LL_CTRL_PROC_CONN_PARAM_REQ));

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}
/*
 * Central rejects the request with Different Transaction Collision and only
 * then sends its channel map update in the same connection event. The
 * request is retried once the channel map update instant has passed.
 */
TEST_CASE_SELF(test_ll_conn_param_req_retry_reject_before_chan_map)
{
    struct ble_ll_conn_sm *connsm;
    int rc;

    connsm = test_periph_conn_create();

    rc = test_hci_conn_update(connsm, 0x0050);
    TEST_ASSERT_FATAL(rc == 0);
    TEST_ASSERT_FATAL(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_CONN_PARAM_REQ);

    test_rx_reject_ext_ind(connsm, BLE_LL_CTRL_CONN_PARM_REQ, BLE_ERR_DIFF_TRANS_COLL);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_IDLE);
    TEST_ASSERT(IS_PENDING_CTRL_PROC(connsm, BLE_LL_CTRL_PROC_CONN_PARAM_REQ));
    TEST_ASSERT(connsm->flags.conn_update_host_initd);

    test_rx_chan_map_ind(connsm, connsm->event_cntr + 2);
    TEST_ASSERT_FATAL(connsm->flags.chanmap_update_sched);

    /* Request waits for the channel map update instant */
    test_conn_event_end(connsm);
    TEST_ASSERT(connsm->flags.chanmap_update_sched);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_IDLE);

    test_conn_event_end(connsm);
    TEST_ASSERT(!connsm->flags.chanmap_update_sched);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_CONN_PARAM_REQ);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

/*
 * Central rejects the request with Different Transaction Collision without
 * a procedure with instant known to the peripheral. The request is sent
 * again in the next connection event.
 */
TEST_CASE_SELF(test_ll_conn_param_req_retry_reject_without_instant)
{
    struct ble_ll_conn_sm *connsm;
    int rc;

    connsm = test_periph_conn_create();

    rc = test_hci_conn_update(connsm, 0x0050);
    TEST_ASSERT_FATAL(rc == 0);

    test_rx_reject_ext_ind(connsm, BLE_LL_CTRL_CONN_PARM_REQ, BLE_ERR_DIFF_TRANS_COLL);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_IDLE);
    TEST_ASSERT(IS_PENDING_CTRL_PROC(connsm, BLE_LL_CTRL_PROC_CONN_PARAM_REQ));

    test_conn_event_end(connsm);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_CONN_PARAM_REQ);
    TEST_ASSERT(connsm->conn_param_req_retries == 1);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

/*
 * Central rejects the request with Different Transaction Collision and only
 * then sends its connection update. The request fails when the central's
 * update is applied instead of being taken as completed by it.
 */
TEST_CASE_SELF(test_ll_conn_param_req_retry_reject_before_conn_update)
{
    struct ble_ll_conn_sm *connsm;
    int rc;

    connsm = test_periph_conn_create();

    rc = test_hci_conn_update(connsm, 0x0050);
    TEST_ASSERT_FATAL(rc == 0);

    test_rx_reject_ext_ind(connsm, BLE_LL_CTRL_CONN_PARM_REQ, BLE_ERR_DIFF_TRANS_COLL);
    test_rx_conn_update_ind(connsm, 0x0030, connsm->event_cntr + 1);
    TEST_ASSERT_FATAL(connsm->flags.conn_update_sched);

    /* Central's update is applied, the request fails */
    test_conn_event_end(connsm);
    TEST_ASSERT(connsm->conn_itvl == 0x0030);
    TEST_ASSERT(!IS_PENDING_CTRL_PROC(connsm, BLE_LL_CTRL_PROC_CONN_PARAM_REQ));
    TEST_ASSERT(!connsm->flags.conn_update_host_initd);
    TEST_ASSERT(connsm->cur_ctrl_proc == BLE_LL_CTRL_PROC_IDLE);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}
#endif

#if MYNEWT_VAL(BLE_LL_ROLE_CENTRAL)
static struct ble_ll_conn_sm *
test_central_conn_create(void)
{
    struct ble_ll_conn_sm *connsm;

    connsm = ble_ll_conn_sm_get();
    TEST_ASSERT_FATAL(connsm != NULL);

    connsm->conn_role = BLE_LL_CONN_ROLE_CENTRAL;
    ble_ll_conn_sm_new(connsm);

    connsm->conn_state = BLE_LL_CONN_STATE_ESTABLISHED;
    connsm->conn_features |= BLE_LL_FEAT_CONN_PARM_REQ;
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

    return connsm;
}

static void
test_rx_conn_param_req(struct ble_ll_conn_sm *connsm, uint16_t itvl_min,
                       uint16_t itvl_max, uint16_t timeout, uint16_t offset0)
{
    uint8_t data[BLE_LL_CTRL_CONN_PARAMS_LEN];

    /* Interval_Min, Interval_Max, Latency, Timeout, PreferredPeriodicity,
     * ReferenceConnEventCount, Offset0..Offset5. Offsets other than Offset0
     * are left as 0xffff (none).
     */
    memset(data, 0xff, sizeof(data));
    put_le16(&data[0], itvl_min);
    put_le16(&data[2], itvl_max);
    put_le16(&data[4], 0);
    put_le16(&data[6], timeout);
    data[8] = 0;
    put_le16(&data[9], connsm->event_cntr);
    put_le16(&data[11], offset0);

    test_rx_ctrl_pdu(connsm, BLE_LL_CTRL_CONN_PARM_REQ, data, sizeof(data));
}

/* Interval field of the LL_CONNECTION_UPDATE_IND at the head of the TX
 * queue, built as ble_ll_conn_tx_pdu() does; 0xffff if that is not the PDU.
 */
static uint16_t
test_tx_conn_update_interval(struct ble_ll_conn_sm *connsm)
{
    struct os_mbuf_pkthdr *pkthdr;
    struct os_mbuf *om;
    uint16_t interval = 0xffff;

    pkthdr = STAILQ_FIRST(&connsm->conn_txq);
    TEST_ASSERT_FATAL(pkthdr != NULL);
    STAILQ_REMOVE_HEAD(&connsm->conn_txq, omp_next);
    om = OS_MBUF_PKTHDR_TO_MBUF(pkthdr);

    ble_ll_ctrl_tx_start(connsm, om);
    if (om->om_data[0] == BLE_LL_CTRL_CONN_UPDATE_IND) {
        interval = get_le16(&om->om_data[4]);
    }
    os_mbuf_free_chain(om);

    return interval;
}

/* Control PDU at position idx of the TX queue, NULL if none */
static struct os_mbuf *
test_txq_pdu(struct ble_ll_conn_sm *connsm, int idx)
{
    struct os_mbuf_pkthdr *pkthdr;

    pkthdr = STAILQ_FIRST(&connsm->conn_txq);
    while (pkthdr && idx--) {
        pkthdr = STAILQ_NEXT(pkthdr, omp_next);
    }

    return pkthdr ? OS_MBUF_PKTHDR_TO_MBUF(pkthdr) : NULL;
}

static void
test_assert_collision_reject(struct os_mbuf *om)
{
    TEST_ASSERT_FATAL(om != NULL);
    TEST_ASSERT(om->om_data[0] == BLE_LL_CTRL_REJECT_IND_EXT,
                "request answered with opcode 0x%02x", om->om_data[0]);
    TEST_ASSERT(om->om_data[1] == BLE_LL_CTRL_CONN_PARM_REQ);
    TEST_ASSERT(om->om_data[2] == BLE_ERR_DIFF_TRANS_COLL,
                "rejected with 0x%02x", om->om_data[2]);
}

/*
 * Peripheral sends another LL_CONNECTION_PARAM_REQ while LL_CONNECTION_UPDATE_IND
 * answering its previous request is still queued. The central rejects it with
 * Different Transaction Collision and the queued update is not changed.
 */
TEST_CASE_SELF(test_ll_conn_param_req_collision_ind_queued)
{
    struct ble_ll_conn_sm *connsm;

    connsm = test_central_conn_create();

    test_rx_conn_param_req(connsm, TEST_CONN_ITVL, TEST_CONN_ITVL,
                           TEST_CONN_TIMEOUT, 0xffff);
    TEST_ASSERT_FATAL(test_txq_pdu(connsm, 0)->om_data[0] ==
                      BLE_LL_CTRL_CONN_UPDATE_IND);

    /* Valid request with different parameters */
    test_rx_conn_param_req(connsm, 0x0030, 0x0030, TEST_CONN_TIMEOUT, 0xffff);
    test_assert_collision_reject(test_txq_pdu(connsm, 1));
    TEST_ASSERT(!connsm->flags.conn_update_host_w4reply);

    TEST_ASSERT(test_tx_conn_update_interval(connsm) == TEST_CONN_ITVL);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

/*
 * Peripheral sends LL_CONNECTION_PARAM_REQ after LL_CONNECTION_UPDATE_IND was
 * sent, before its instant. The central rejects it with Different Transaction
 * Collision. Once the update was applied, a new request is accepted.
 */
TEST_CASE_SELF(test_ll_conn_param_req_collision_instant_pending)
{
    struct ble_ll_conn_sm *connsm;
    struct os_mbuf *om;
    int i;

    connsm = test_central_conn_create();

    test_rx_conn_param_req(connsm, TEST_CONN_ITVL, TEST_CONN_ITVL,
                           TEST_CONN_TIMEOUT, 0xffff);
    TEST_ASSERT_FATAL(test_tx_conn_update_interval(connsm) == TEST_CONN_ITVL);
    TEST_ASSERT_FATAL(connsm->flags.conn_update_sched);

    test_rx_conn_param_req(connsm, 0x0030, 0x0030, TEST_CONN_TIMEOUT, 0xffff);
    test_assert_collision_reject(test_txq_pdu(connsm, 0));
    TEST_ASSERT(!connsm->flags.conn_update_host_w4reply);
    om = test_txq_pdu(connsm, 0);
    STAILQ_REMOVE_HEAD(&connsm->conn_txq, omp_next);
    os_mbuf_free_chain(om);

    /* Run connection events until the update is applied at its instant */
    for (i = 0; (i < 20) && connsm->flags.conn_update_sched; i++) {
        test_conn_event_end(connsm);
    }
    TEST_ASSERT_FATAL(!connsm->flags.conn_update_sched);

    test_rx_conn_param_req(connsm, TEST_CONN_ITVL, TEST_CONN_ITVL,
                           TEST_CONN_TIMEOUT, 0xffff);
    TEST_ASSERT(test_txq_pdu(connsm, 0) != NULL);
    TEST_ASSERT(test_txq_pdu(connsm, 0)->om_data[0] ==
                BLE_LL_CTRL_CONN_UPDATE_IND);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

/*
 * LL_CONNECTION_PARAM_REQ with invalid parameters is rejected and does not
 * change the stored parameters of an earlier accepted request, which are
 * used for LL_CONNECTION_UPDATE_IND when it is transmitted.
 */
TEST_CASE_SELF(test_ll_conn_param_req_rejected_keeps_params)
{
    struct ble_ll_conn_sm *connsm;
    struct os_mbuf *om;
    int i;

    connsm = test_central_conn_create();

    /* Accepted anchor point move, applied at its instant */
    test_rx_conn_param_req(connsm, TEST_CONN_ITVL, TEST_CONN_ITVL,
                           TEST_CONN_TIMEOUT, 0xffff);
    TEST_ASSERT_FATAL(test_tx_conn_update_interval(connsm) == TEST_CONN_ITVL);
    for (i = 0; (i < 20) && connsm->flags.conn_update_sched; i++) {
        test_conn_event_end(connsm);
    }
    TEST_ASSERT_FATAL(!connsm->flags.conn_update_sched);

    /* Request with invalid parameters (interval 0) */
    test_rx_conn_param_req(connsm, 0, 0, 100, 0xffff);
    om = test_txq_pdu(connsm, 0);
    TEST_ASSERT_FATAL(om != NULL);
    TEST_ASSERT(om->om_data[0] == BLE_LL_CTRL_REJECT_IND_EXT);
    TEST_ASSERT(om->om_data[1] == BLE_LL_CTRL_CONN_PARM_REQ);
    TEST_ASSERT(om->om_data[2] == BLE_ERR_INV_LMP_LL_PARM);

    TEST_ASSERT(connsm->conn_cp.interval_min == TEST_CONN_ITVL);
    TEST_ASSERT(connsm->conn_cp.interval_max == TEST_CONN_ITVL);
    TEST_ASSERT(connsm->conn_cp.timeout == TEST_CONN_TIMEOUT);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}
#endif

TEST_SUITE(ble_ll_conn_proc_test_suite)
{
#if MYNEWT_VAL(BLE_LL_ROLE_CENTRAL)
    test_ll_conn_param_req_collision_ind_queued();
    test_ll_conn_param_req_collision_instant_pending();
    test_ll_conn_param_req_rejected_keeps_params();
#endif
#if MYNEWT_VAL(BLE_LL_ROLE_PERIPHERAL)
    test_ll_conn_param_req_deferred_by_chan_map();
    test_ll_conn_param_req_rejected_by_conn_update();
    test_ll_conn_param_req_cancelled_by_conn_update();
    test_ll_conn_param_req_no_retry_on_conn_update();
    test_ll_conn_param_req_retry_limit();
    test_ll_conn_param_req_retry_reject_before_chan_map();
    test_ll_conn_param_req_retry_reject_without_instant();
    test_ll_conn_param_req_retry_reject_before_conn_update();
#endif
}
