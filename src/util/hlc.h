#ifndef BRS_UTIL_HLC_H
#define BRS_UTIL_HLC_H

#include "util/common.h"


// hybrid logical clock: 48 bits of wall-clock milliseconds since the Unix epoch, 16 bits of a
// counter. Values only grow on a device, and every value a device has seen from another one is
// below its next own value, so last-writer-wins by (hlc, device) follows causality even when
// the wall clocks of the devices disagree
typedef uint64_t brs_hlc_t;

struct brs_clock_t {
	brs_hlc_t last; // the greatest value issued or observed
};

// a remote value counts at most this far ahead of the local wall clock
#define BRS_HLC_MAX_AHEAD_MS (24ull * 3600 * 1000)

static inline uint64_t brs_hlc_ms(brs_hlc_t h) { return h >> 16; }
// saturates (past the year 10889)
static inline brs_hlc_t brs_hlc_from_ms(uint64_t ms) { return ms > UINT64_MAX >> 16 ? UINT64_MAX : ms << 16; }

// the next value: above every value issued or observed, at least the wall clock (it stays at
// UINT64_MAX once there, rather than wrapping to 0)
brs_hlc_t brs_hlc_now(struct brs_clock_t *c, uint64_t wall_ms);
// a value received from another device. One beyond the local wall clock + BRS_HLC_MAX_AHEAD_MS
// counts as that much: a device whose clock is far ahead (or a forged stamp) cannot drag every
// other device's clock there for good. Last-writer-wins still compares the ops' own stamps
void brs_hlc_observe(struct brs_clock_t *c, brs_hlc_t remote, uint64_t wall_ms);
// the wall clock in milliseconds since the Unix epoch
uint64_t brs_wall_ms(void);

#endif // BRS_UTIL_HLC_H
