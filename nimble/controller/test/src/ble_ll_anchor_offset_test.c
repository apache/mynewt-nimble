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

#include <inttypes.h>
#include <stdint.h>
#include <stdlib.h>
#include <controller/ble_ll_tmr.h>
#include <testutil/testutil.h>

#define FREQ             MYNEWT_VAL(OS_CPUTIME_FREQ)

/* Periodic advertising interval range */
#define PADV_ITVL_MIN_US (0x0006 * 1250)
#define PADV_ITVL_MAX_US (0xffff * 1250)

/*
 * Schedule num_events events the same way periodic advertising and BIG do
 * (increment anchor offset, then calculate event) and check that each event
 * starts n * itvl_us after the first anchor and the anchor is moved every
 * offset_max events.
 */
static void
anchor_events_check(uint32_t itvl_us, uint32_t num_events, uint32_t start, uint8_t start_rem_us)
{
    struct ble_ll_tmr_anchor anchor;
    uint32_t anchor_moves = 0;
    uint32_t event;
    uint8_t event_rem_us;
    int64_t err;
    uint32_t n;

    ble_ll_tmr_anchor_init(&anchor, start, start_rem_us, itvl_us);

    for (n = 1; n <= num_events; n++) {
        anchor.offset++;
        ble_ll_tmr_anchor_event(&anchor, &event, &event_rem_us);
        if (anchor.offset == 0) {
            anchor_moves++;
        }

        /* Error in 1/FREQ us units, ticks wrap-around is fine */
        err = (int64_t)(uint32_t)(event - start) * 1000000 +
              ((int64_t)event_rem_us - start_rem_us) * FREQ -
              (int64_t)n * itvl_us * FREQ;
        TEST_ASSERT_FATAL(llabs(err) < 2 * FREQ,
                          "itvl %" PRIu32 " us event %" PRIu32 ": %lld/%d us off",
                          itvl_us, n, (long long)err, FREQ);
    }

    TEST_ASSERT(anchor_moves == num_events / anchor.offset_max,
                "itvl %" PRIu32 " us: anchor moved %" PRIu32 " times, expected %" PRIu32,
                itvl_us, anchor_moves, num_events / anchor.offset_max);
}

static uint16_t
anchor_offset_max(uint32_t itvl_us)
{
    struct ble_ll_tmr_anchor anchor;

    ble_ll_tmr_anchor_init(&anchor, 0, 0, itvl_us);

    return anchor.offset_max;
}

TEST_CASE_SELF(ble_ll_anchor_offset_test_max)
{
    TEST_ASSERT(anchor_offset_max(PADV_ITVL_MIN_US) == UINT16_MAX);
    TEST_ASSERT(anchor_offset_max(65537) == UINT16_MAX);
    TEST_ASSERT(anchor_offset_max(65538) == 65534);
    TEST_ASSERT(anchor_offset_max(100000) == 42949);
    TEST_ASSERT(anchor_offset_max(PADV_ITVL_MAX_US) == 52);
}

/* uint16_t anchor offset limit */
TEST_CASE_SELF(ble_ll_anchor_offset_test_itvl_min)
{
    anchor_events_check(PADV_ITVL_MIN_US, 140000, 0xfff00000, 0);
}

/* Both limits give the same anchor offset */
TEST_CASE_SELF(ble_ll_anchor_offset_test_itvl_65537us)
{
    anchor_events_check(65537, 140000, 0x12345678, 7);
}

/* uint32_t product limit, anchor moved 3 times */
TEST_CASE_SELF(ble_ll_anchor_offset_test_itvl_100ms)
{
    anchor_events_check(100000, 130000, 0xfff00000, 13);
}

TEST_CASE_SELF(ble_ll_anchor_offset_test_itvl_max)
{
    anchor_events_check(PADV_ITVL_MAX_US, 300, 0x12345678, 30);
}

TEST_SUITE(ble_ll_anchor_offset_test_suite)
{
    ble_ll_anchor_offset_test_max();
    ble_ll_anchor_offset_test_itvl_min();
    ble_ll_anchor_offset_test_itvl_65537us();
    ble_ll_anchor_offset_test_itvl_100ms();
    ble_ll_anchor_offset_test_itvl_max();
}
