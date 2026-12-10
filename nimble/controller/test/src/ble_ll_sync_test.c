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
#include <nimble/ble.h>
#include <nimble/hci_common.h>
#include <nimble/transport.h>
#include <controller/ble_ll.h>
#include <controller/ble_ll_conn.h>
#include <controller/ble_ll_scan.h>
#include <controller/ble_ll_sync.h>
#include <controller/ble_ll_ctrl.h>
#include <controller/ble_ll_hci.h>
#include <controller/ble_ll_sched.h>
#include <controller/ble_ll_tmr.h>
#include <os/os_mbuf.h>
#include <testutil/testutil.h>
#include "ble_ll_conn_priv.h"

#if MYNEWT_VAL(BLE_LL_CFG_FEAT_LL_PERIODIC_ADV)

static uint8_t test_adv_addr[6] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0xc6 };

/* SyncInfo with valid offset and interval and all-zero channel map */
static void
test_sync_syncinfo_zero_chan_map(uint8_t *syncinfo)
{
    memset(syncinfo, 0, BLE_LL_EXT_ADV_SYNC_INFO_SIZE);

    /* Sync Packet Offset */
    syncinfo[0] = 0x10;
    /* Interval */
    put_le16(&syncinfo[2], 0x0050);
    /* Channel Map left all-zero */
    /* Access Address */
    put_le32(&syncinfo[9], 0x8e89bed6);
    /* CRCInit */
    syncinfo[13] = 0x55;
    syncinfo[14] = 0x55;
    syncinfo[15] = 0x55;
}

TEST_CASE_SELF(test_ll_sync_info_zero_chan_map)
{
    struct ble_hci_le_periodic_adv_create_sync_cp cmd;
    uint8_t syncinfo[BLE_LL_EXT_ADV_SYNC_INFO_SIZE];
    struct ble_ll_scan_addr_data addrd;
    struct ble_mbuf_hdr rxhdr;
    int rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.sid = 1;
    cmd.peer_addr_type = BLE_ADDR_RANDOM;
    memcpy(cmd.peer_addr, test_adv_addr, 6);
    cmd.sync_timeout = htole16(100);

    rc = ble_ll_sync_create((uint8_t *)&cmd, sizeof(cmd));
    TEST_ASSERT_FATAL(rc == 0);

    memset(&addrd, 0, sizeof(addrd));
    addrd.adv_addr = test_adv_addr;
    addrd.adv_addr_type = BLE_ADDR_RANDOM;
#if MYNEWT_VAL(BLE_LL_CFG_FEAT_LL_PRIVACY)
    addrd.rpa_index = -1;
#endif

    memset(&rxhdr, 0, sizeof(rxhdr));

    test_sync_syncinfo_zero_chan_map(syncinfo);

    /* SyncInfo with no used channels shall be ignored */
    ble_ll_sync_info_event(&addrd, 1, &rxhdr, syncinfo);

    ble_ll_sync_reset();
}

/*
 * Periodic sync driven by received PDUs.
 *
 * A sync is created from SyncInfo as received in AUX_ADV_IND. AUX_SYNC_IND
 * PDUs are then passed to ble_ll_sync_rx_pkt_in() as by the LL task, and
 * the event end queued by it is run from the LL event queue, which
 * calculates the next sync event (and its channel).
 */
static struct ble_ll_sync_sm *test_sync_sm;

static void
test_sync_sched_rmv_cb(struct ble_ll_sched_item *sch)
{
    test_sync_sm = sch->cb_arg;
}

static void
test_sync_syncinfo(uint8_t *syncinfo, uint16_t event_cntr)
{
    test_sync_syncinfo_zero_chan_map(syncinfo);

    /* All data channels used */
    syncinfo[4] = 0xff;
    syncinfo[5] = 0xff;
    syncinfo[6] = 0xff;
    syncinfo[7] = 0xff;
    syncinfo[8] = 0x1f;
    put_le16(&syncinfo[16], event_cntr);
}

/* Creates sync from SyncInfo, returns sync in synchronizing state */
static struct ble_ll_sync_sm *
test_sync_establishing(uint16_t event_cntr)
{
    struct ble_hci_le_periodic_adv_create_sync_cp cmd;
    uint8_t syncinfo[BLE_LL_EXT_ADV_SYNC_INFO_SIZE];
    struct ble_ll_scan_addr_data addrd;
    struct ble_mbuf_hdr rxhdr;
    int rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.sid = 1;
    cmd.peer_addr_type = BLE_ADDR_RANDOM;
    memcpy(cmd.peer_addr, test_adv_addr, 6);
    cmd.sync_timeout = htole16(100);

    rc = ble_ll_sync_create((uint8_t *)&cmd, sizeof(cmd));
    TEST_ASSERT_FATAL(rc == 0);

    memset(&addrd, 0, sizeof(addrd));
    addrd.adv_addr = test_adv_addr;
    addrd.adv_addr_type = BLE_ADDR_RANDOM;
#if MYNEWT_VAL(BLE_LL_CFG_FEAT_LL_PRIVACY)
    addrd.rpa_index = -1;
#endif

    memset(&rxhdr, 0, sizeof(rxhdr));
    rxhdr.rxinfo.phy_mode = BLE_PHY_MODE_1M;
    rxhdr.beg_cputime = ble_ll_tmr_get();

    test_sync_syncinfo(syncinfo, event_cntr);
    ble_ll_sync_info_event(&addrd, 1, &rxhdr, syncinfo);

    /* Sync events are run by the test, not by the scheduler */
    test_sync_sm = NULL;
    ble_ll_sched_rmv_elem_type(BLE_LL_SCHED_TYPE_SYNC, test_sync_sched_rmv_cb);
    TEST_ASSERT_FATAL(test_sync_sm != NULL);

    return test_sync_sm;
}

/* ACAD Channel Map Update Indication (AD type 0x28) */
static uint8_t *
test_acad_chmu(uint8_t *acad, const uint8_t *map, uint16_t instant)
{
    acad[0] = 1 + 5 + 2;
    acad[1] = 0x28;
    memcpy(&acad[2], map, 5);
    put_le16(&acad[7], instant);

    return acad + 9;
}

/* AUX_SYNC_IND with no AdvData, optional AuxPtr and given ACAD, as received
 * with valid CRC
 */
static void
test_sync_rx_aux_sync_ind_aux(struct ble_ll_sync_sm *sm, const uint8_t *aux,
                              const uint8_t *acad, uint8_t acad_len)
{
    uint8_t aux_len = aux ? BLE_LL_EXT_ADV_AUX_PTR_SIZE : 0;
    struct ble_mbuf_hdr *hdr;
    struct os_mbuf *om;
    uint8_t *buf;

    om = os_msys_get_pkthdr(BLE_LL_PDU_HDR_LEN + 255,
                            sizeof(struct ble_mbuf_hdr));
    TEST_ASSERT_FATAL(om != NULL);

    hdr = BLE_MBUF_HDR_PTR(om);
    memset(hdr, 0, sizeof(*hdr));
    hdr->rxinfo.flags = BLE_MBUF_HDR_F_CRC_OK;
    hdr->rxinfo.user_data = sm;
    hdr->beg_cputime = ble_ll_tmr_get();

    buf = om->om_data;
    buf[0] = BLE_ADV_PDU_TYPE_ADV_EXT_IND;
    /* Extended Header Length includes flags, Adv Mode is 0 */
    buf[2] = 1 + aux_len + acad_len;
    buf[1] = 1 + buf[2];
    /* No fields other than AuxPtr and ACAD in Extended Header */
    buf[3] = aux ? (1 << BLE_LL_EXT_ADV_AUX_PTR_BIT) : 0;
    if (aux) {
        memcpy(&buf[4], aux, aux_len);
    }
    memcpy(&buf[4 + aux_len], acad, acad_len);
    om->om_len = BLE_LL_PDU_HDR_LEN + buf[1];
    OS_MBUF_PKTHDR(om)->omp_len = om->om_len;

    ble_ll_sync_rx_pkt_in(om, hdr);
    os_mbuf_free_chain(om);
}

static void
test_sync_rx_aux_sync_ind(struct ble_ll_sync_sm *sm, const uint8_t *acad,
                          uint8_t acad_len)
{
    test_sync_rx_aux_sync_ind_aux(sm, NULL, acad, acad_len);
}

/* Runs LL events queued so far, i.e. end of sync event */
static void
test_ll_events_run(void)
{
    struct ble_npl_event *ev;

    while ((ev = ble_npl_eventq_get(&g_ble_ll_data.ll_evq, 0))) {
        ble_npl_event_run(ev);
    }
}

static const uint8_t test_map_all[5] = { 0xff, 0xff, 0xff, 0xff, 0x1f };
static const uint8_t test_map_some[5] = { 0x0f, 0x00, 0xf0, 0x00, 0x00 };
static const uint8_t test_map_none[5] = { 0x00, 0x00, 0x00, 0x00, 0x00 };

/* Valid channel map update in ACAD is applied at its instant */
TEST_CASE_SELF(test_ll_sync_acad_chan_map_update)
{
    struct ble_ll_sync_sm *sm;
    uint8_t acad[9];

    sm = test_sync_establishing(0);

    test_acad_chmu(acad, test_map_some, 1);
    test_sync_rx_aux_sync_ind(sm, acad, sizeof(acad));
    test_ll_events_run();

    ble_ll_sync_reset();
}

/* Channel map update with no used channels in ACAD shall be ignored */
TEST_CASE_SELF(test_ll_sync_acad_zero_chan_map)
{
    struct ble_ll_sync_sm *sm;
    uint8_t acad[9];

    sm = test_sync_establishing(0);

    test_acad_chmu(acad, test_map_none, 1);
    test_sync_rx_aux_sync_ind(sm, acad, sizeof(acad));
    test_ll_events_run();

    ble_ll_sync_reset();
}

/*
 * Valid channel map update followed by one with no used channels in the
 * same ACAD. The invalid one shall not replace the pending valid one.
 * Affected versions apply the empty map at the instant and assert in
 * CSA #2 remapping (ble_ll_utils_csa2_remap2chan()) when the next sync
 * event is calculated at the end of this event.
 */
TEST_CASE_SELF(test_ll_sync_acad_valid_then_zero_chan_map)
{
    struct ble_ll_sync_sm *sm;
    uint8_t acad[18];
    uint8_t *p;

    sm = test_sync_establishing(0);

    p = test_acad_chmu(acad, test_map_all, 1);
    test_acad_chmu(p, test_map_none, 1);
    test_sync_rx_aux_sync_ind(sm, acad, sizeof(acad));
    test_ll_events_run();

    ble_ll_sync_reset();
}

static void
test_hci_event_mask_cmd(uint16_t opcode, uint64_t mask)
{
    struct ble_hci_cmd *cmd;

    /* Buffer is reused for response, which host may not free as it is not
     * running here. There is only one command buffer so use event one.
     */
    cmd = ble_transport_alloc_evt(0);
    TEST_ASSERT_FATAL(cmd != NULL);

    cmd->opcode = htole16(opcode);
    cmd->length = sizeof(mask);
    put_le64(cmd->data, mask);

    ble_transport_to_ll_cmd_impl(cmd);
    test_ll_events_run();
}

static void
test_event_masks_set(uint64_t mask, uint64_t le_mask)
{
    test_hci_event_mask_cmd(BLE_HCI_OP(BLE_HCI_OGF_CTLR_BASEBAND,
                                       BLE_HCI_OCF_CB_SET_EVENT_MASK), mask);
    test_hci_event_mask_cmd(BLE_HCI_OP(BLE_HCI_OGF_LE,
                                       BLE_HCI_OCF_LE_SET_EVENT_MASK), le_mask);
}

/*
 * Invalid ACAD in AUX_SYNC_IND with AuxPtr. The event is ended, so chain
 * shall not be left scheduled, as the same item is used for the next event.
 */
TEST_CASE_SELF(test_ll_sync_acad_zero_chan_map_aux)
{
    /* Channel 5, offset 333 * 30 usecs, LE 1M PHY */
    const uint8_t aux[BLE_LL_EXT_ADV_AUX_PTR_SIZE] = { 5, 0x4d, 0x01 };
    struct ble_ll_sync_sm *sm;
    uint8_t acad[9];

    /* Chain is scheduled only if reports are enabled */
    test_event_masks_set(1ULL << (BLE_HCI_EVCODE_LE_META - 1),
                         1ULL << (BLE_HCI_LE_SUBEV_PERIODIC_ADV_RPT - 1));
    TEST_ASSERT_FATAL(
        ble_ll_hci_is_le_event_enabled(BLE_HCI_LE_SUBEV_PERIODIC_ADV_RPT));

    sm = test_sync_establishing(0);

    test_acad_chmu(acad, test_map_none, 1);
    test_sync_rx_aux_sync_ind_aux(sm, aux, acad, sizeof(acad));
    test_ll_events_run();

    ble_ll_sync_reset();
    test_event_masks_set(0, 0);
}

#if MYNEWT_VAL(BLE_LL_CFG_FEAT_LL_PERIODIC_ADV_SYNC_TRANSFER)
/* Reserved bits shall not be counted as used channels */
static const uint8_t test_map_one[5] = { 0x10, 0x00, 0x00, 0x00, 0xe0 };

/* Starts scheduled sync event, i.e. takes it off the scheduler queue */
static void
test_sync_event_start(struct ble_ll_sync_sm *sm)
{
    test_sync_sm = NULL;
    ble_ll_sched_rmv_elem_type(BLE_LL_SCHED_TYPE_SYNC, test_sync_sched_rmv_cb);
    TEST_ASSERT_FATAL(test_sync_sm == sm);
}

/* Checks channel map used by sync, as sent in LL_PERIODIC_SYNC_IND */
static void
test_sync_chan_map_check(const uint8_t *map)
{
    struct ble_hci_le_periodic_adv_sync_transfer_cp cmd;
    uint8_t rsp[sizeof(struct ble_hci_le_periodic_adv_sync_transfer_rp)];
    struct ble_ll_conn_sm *connsm;
    struct os_mbuf *om;
    uint8_t rsplen;
    int rc;

    connsm = ble_ll_conn_sm_get();
    TEST_ASSERT_FATAL(connsm != NULL);

    connsm->conn_role = BLE_LL_CONN_ROLE_CENTRAL;
    ble_ll_conn_sm_new(connsm);
    connsm->conn_state = BLE_LL_CONN_STATE_ESTABLISHED;
    memset(connsm->remote_features, 0xff, sizeof(connsm->remote_features));
    connsm->conn_itvl = 0x0028;
    ble_ll_conn_itvl_to_ticks(connsm->conn_itvl, &connsm->conn_itvl_ticks,
                              &connsm->conn_itvl_usecs);
    connsm->anchor_point = ble_ll_tmr_get();

    memset(&cmd, 0, sizeof(cmd));
    cmd.conn_handle = htole16(connsm->conn_handle);
    cmd.sync_handle = 0;

    rc = ble_ll_sync_transfer((uint8_t *)&cmd, sizeof(cmd), rsp, &rsplen);
    TEST_ASSERT_FATAL(rc == 0, "rc=%d", rc);

    TEST_ASSERT_FATAL(!STAILQ_EMPTY(&connsm->conn_txq));
    om = OS_MBUF_PKTHDR_TO_MBUF(STAILQ_LAST(&connsm->conn_txq, os_mbuf_pkthdr,
                                            omp_next));
    TEST_ASSERT_FATAL(om->om_data[0] == BLE_LL_CTRL_PERIODIC_SYNC_IND);

    /* Opcode, ID, SyncInfo up to Channel Map. SCA is in top bits of map */
    TEST_ASSERT(!memcmp(&om->om_data[7], map, 4));
    TEST_ASSERT((om->om_data[11] & 0x1f) == map[4]);

    ble_ll_conn_end(connsm, BLE_ERR_CONN_TERM_LOCAL);
}

/*
 * Pending channel map update followed by one with less than 2 channels used,
 * in the same or in the next AUX_SYNC_IND. The invalid one shall be ignored
 * and the pending one shall be applied at its instant.
 */
static void
test_sync_acad_invalid_after_valid(const uint8_t *map, bool same_pdu)
{
    struct ble_ll_sync_sm *sm;
    uint8_t acad[18];
    uint8_t *p;

    sm = test_sync_establishing(0);

    /* No invalid data in this one so sync is established */
    p = test_acad_chmu(acad, test_map_all, 1);
    test_sync_rx_aux_sync_ind(sm, acad, p - acad);
    test_ll_events_run();
    test_sync_chan_map_check(test_map_all);

    p = test_acad_chmu(acad, test_map_some, 3);
    if (!same_pdu) {
        test_sync_event_start(sm);
        test_sync_rx_aux_sync_ind(sm, acad, p - acad);
        test_ll_events_run();
        test_sync_chan_map_check(test_map_all);
        p = acad;
    }

    p = test_acad_chmu(p, map, 2);
    test_sync_event_start(sm);
    test_sync_rx_aux_sync_ind(sm, acad, p - acad);
    test_ll_events_run();
    if (same_pdu) {
        test_sync_chan_map_check(test_map_all);
        test_sync_event_start(sm);
        test_sync_rx_aux_sync_ind(sm, NULL, 0);
        test_ll_events_run();
    }
    test_sync_chan_map_check(test_map_some);

    ble_ll_sync_reset();
}

TEST_CASE_SELF(test_ll_sync_acad_invalid_after_valid)
{
    test_sync_acad_invalid_after_valid(test_map_none, true);
    test_sync_acad_invalid_after_valid(test_map_none, false);
    test_sync_acad_invalid_after_valid(test_map_one, true);
    test_sync_acad_invalid_after_valid(test_map_one, false);
}

TEST_CASE_SELF(test_ll_sync_periodic_ind_zero_chan_map)
{
    uint8_t sync_ind[34];
    struct ble_ll_conn_sm connsm;

    memset(&connsm, 0, sizeof(connsm));
    memset(sync_ind, 0, sizeof(sync_ind));

    test_sync_syncinfo_zero_chan_map(&sync_ind[2]);

    /* SID 1, random address */
    sync_ind[24] = 0x11;
    /* LE 1M PHY */
    sync_ind[25] = 0x01;
    memcpy(&sync_ind[26], test_adv_addr, 6);

    /* LL_PERIODIC_SYNC_IND with no used channels shall be ignored */
    ble_ll_sync_periodic_ind(&connsm, sync_ind, 0x01, 0, 100);

    ble_ll_sync_reset();
}
#endif

TEST_SUITE(ble_ll_sync_test_suite)
{
    test_ll_sync_info_zero_chan_map();
#if MYNEWT_VAL(BLE_LL_CFG_FEAT_LL_PERIODIC_ADV_SYNC_TRANSFER)
    test_ll_sync_periodic_ind_zero_chan_map();
#endif
    test_ll_sync_acad_chan_map_update();
    test_ll_sync_acad_zero_chan_map();
    test_ll_sync_acad_valid_then_zero_chan_map();
#if MYNEWT_VAL(BLE_LL_CFG_FEAT_LL_PERIODIC_ADV_SYNC_TRANSFER)
    test_ll_sync_acad_invalid_after_valid();
#endif
    test_ll_sync_acad_zero_chan_map_aux();
}

#else

TEST_SUITE(ble_ll_sync_test_suite)
{
}

#endif
