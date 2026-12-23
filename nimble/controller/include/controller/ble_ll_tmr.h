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

#ifndef H_BLE_LL_TMR_
#define H_BLE_LL_TMR_

#include "os/os_cputime.h"
#include "controller/ble_ll.h"

#ifdef __cplusplus
extern "C" {
#endif

#define USECS_PER_TICK      ((1000000 + MYNEWT_VAL(OS_CPUTIME_FREQ) - 1) / \
                             MYNEWT_VAL(OS_CPUTIME_FREQ))

#define LL_TMR_LT(_t1, _t2)     ((int32_t)((_t1) - (_t2)) < 0)
#define LL_TMR_GT(_t1, _t2)     ((int32_t)((_t1) - (_t2)) > 0)
#define LL_TMR_GEQ(_t1, _t2)    ((int32_t)((_t1) - (_t2)) >= 0)
#define LL_TMR_LEQ(_t1, _t2)    ((int32_t)((_t1) - (_t2)) <= 0)

typedef void (ble_ll_tmr_cb)(void *arg);

struct ble_ll_tmr {
    struct hal_timer t;
};

struct ble_ll_tmr_anchor {
    uint32_t ticks;
    uint32_t itvl_us;
    uint16_t offset;
    uint16_t offset_max;
    uint8_t rem_us;
};

static inline uint32_t
ble_ll_tmr_get(void)
{
    return os_cputime_get32();
}

static inline uint32_t
ble_ll_tmr_t2u(uint32_t ticks)
{
#if MYNEWT_VAL(OS_CPUTIME_FREQ) == 31250
    return ticks * 32;
#endif
#if MYNEWT_VAL(OS_CPUTIME_FREQ) == 32000
    return ticks * 125 / 4;
#endif

    return os_cputime_ticks_to_usecs(ticks);
}

static inline uint32_t
ble_ll_tmr_u2t(uint32_t usecs)
{
#if MYNEWT_VAL(OS_CPUTIME_FREQ) == 31250
    return usecs / 32;
#endif
#if MYNEWT_VAL(OS_CPUTIME_FREQ) == 32000
    return usecs * 4 / 125;
#endif
#if MYNEWT_VAL(OS_CPUTIME_FREQ) == 32768
#if __ARM_FEATURE_IDIV
    if (usecs < 131072) {
        return (usecs * 32768) / 1000000;
    } else {
        return ((uint64_t)usecs * 32768) / 1000000;
    }
#else
    if (usecs <= 31249) {
        return (usecs * 137439) / 4194304;
    }
#endif
#endif

    return os_cputime_usecs_to_ticks(usecs);
}

static inline uint32_t
ble_ll_tmr_u2t_up(uint32_t usecs)
{
    return ble_ll_tmr_u2t(usecs + (USECS_PER_TICK - 1));
}

static inline uint32_t
ble_ll_tmr_u2t_r(uint32_t usecs, uint8_t *rem_us)
{
    uint32_t ticks;

    ticks = ble_ll_tmr_u2t(usecs);
    *rem_us = usecs - ble_ll_tmr_t2u(ticks);
    if (*rem_us == USECS_PER_TICK) {
        *rem_us = 0;
        ticks++;
    }

    return ticks;
}

static inline void
ble_ll_tmr_add(uint32_t *ticks, uint8_t *rem_us, uint32_t usecs)
{
    uint32_t t_ticks;
    uint8_t t_rem_us;

    t_ticks = ble_ll_tmr_u2t_r(usecs, &t_rem_us);

    *ticks += t_ticks;
    *rem_us += t_rem_us;
    if (*rem_us >= USECS_PER_TICK) {
        *rem_us -= USECS_PER_TICK;
        *ticks += 1;
    }
}

static inline void
ble_ll_tmr_add_u(uint32_t *ticks, uint8_t *rem_us, uint8_t usecs)
{
    BLE_LL_ASSERT(usecs < USECS_PER_TICK);

    *rem_us += usecs;
    if (*rem_us >= USECS_PER_TICK) {
        *rem_us -= USECS_PER_TICK;
        *ticks += 1;
    }
}

static inline void
ble_ll_tmr_sub(uint32_t *ticks, uint8_t *rem_us, uint32_t usecs)
{
    uint32_t t_ticks;
    uint8_t t_rem_us;

    if (usecs <= *rem_us) {
        *rem_us -= usecs;
        return;
    }

    usecs -= *rem_us;
    *rem_us = 0;

    t_ticks = ble_ll_tmr_u2t_r(usecs, &t_rem_us);
    if (t_rem_us) {
        t_ticks += 1;
        *rem_us = USECS_PER_TICK - t_rem_us;
    }

    *ticks -= t_ticks;
}

static inline void
ble_ll_tmr_anchor_init(struct ble_ll_tmr_anchor *anchor, uint32_t ticks,
                       uint8_t rem_us, uint32_t itvl_us)
{
    uint32_t offset_max;

    BLE_LL_ASSERT(itvl_us > 0);

    offset_max = UINT32_MAX / itvl_us;
    if (offset_max > UINT16_MAX) {
        offset_max = UINT16_MAX;
    }

    anchor->ticks = ticks;
    anchor->rem_us = rem_us;
    anchor->itvl_us = itvl_us;
    anchor->offset = 0;
    anchor->offset_max = offset_max;
}

static inline void
ble_ll_tmr_anchor_event(struct ble_ll_tmr_anchor *anchor, uint32_t *ticks, uint8_t *rem_us)
{
    BLE_LL_ASSERT(anchor->offset <= anchor->offset_max);

    *ticks = anchor->ticks;
    *rem_us = anchor->rem_us;
    ble_ll_tmr_add(ticks, rem_us, anchor->itvl_us * anchor->offset);

    if (anchor->offset == anchor->offset_max) {
        anchor->ticks = *ticks;
        anchor->rem_us = *rem_us;
        anchor->offset = 0;
    }
}

static inline void
ble_ll_tmr_init(struct ble_ll_tmr *tmr, ble_ll_tmr_cb *cb, void *arg)
{
    os_cputime_timer_init(&tmr->t, cb, arg);
}

static inline void
ble_ll_tmr_start(struct ble_ll_tmr *tmr, uint32_t tgt)
{
    os_cputime_timer_start(&tmr->t, tgt);
}

static inline void
ble_ll_tmr_stop(struct ble_ll_tmr *tmr)
{
    os_cputime_timer_stop(&tmr->t);
}

#ifdef __cplusplus
}
#endif

#endif /* H_BLE_LL_TMR_ */