// SPDX-License-Identifier: GPL-2.0
/* Global17 MATT congestion callbacks. Object comparison only, never registered.
 * See MiCode bsp-lhasa-x-oss mi_net/mibbr/tcp_mibbr.c for shared BBR logic.
 * MATT sockets have a private layout, not the tcp_sock layout.
 */
#include <net/tcp.h>

#define MATT_CONST_CWND 1000U
#define MATT_MIN_TSO_RATE 1200000U

/* Observed private fields, relative to the embedded struct sock. */
#define matt_u32(sk, offset) (*(u32 *)((u8 *)(sk) + (offset)))
#define matt_cwnd(sk) matt_u32(sk, 0x52c)
#define matt_ssthresh(sk) matt_u32(sk, 0x54c)
#define matt_bbr_state(sk) matt_u32(sk, 0x590)
#define matt_prior_cwnd(sk) matt_u32(sk, 0x5a8)
static __used u32 const_ssthresh(struct sock *sk)
{
	return MATT_CONST_CWND;
}
static __used void const_set_state(struct sock *sk, u8 state)
{
	if (state == TCP_CA_Loss)
		matt_cwnd(sk) = MATT_CONST_CWND;
}
static __used void const_main(struct sock *sk, const struct rate_sample *rs)
{
	matt_cwnd(sk) = MATT_CONST_CWND;
}
static __used u32 const_undo(struct sock *sk)
{
	return matt_cwnd(sk);
}
static __used void const_init(struct sock *sk)
{
	matt_cwnd(sk) = MATT_CONST_CWND;
}

static u32 bbr_ssthresh(struct sock *sk)
{
	u32 state = matt_bbr_state(sk);
	u32 prev_ca_state = (state >> 3) & 7;
	u32 mode = state & 7;

	if (prev_ca_state < TCP_CA_Recovery && mode != 3 /* BBR_PROBE_RTT */)
		matt_prior_cwnd(sk) = matt_cwnd(sk);
	else
		matt_prior_cwnd(sk) = max(matt_prior_cwnd(sk), matt_cwnd(sk));
	return matt_ssthresh(sk);
}

static u32 bbr_min_tso_segs(struct sock *sk)
{
	return sk->sk_pacing_rate < MATT_MIN_TSO_RATE / 8 ? 1 : 2;
}

static u32 bbr_sndbuf_expand(struct sock *sk)
{
	return 3;
}

/* Retain the callback type information for KCFI comparison. */
static const struct tcp_congestion_ops __used constant_ops = {
	.init = const_init, .cong_control = const_main, .ssthresh = const_ssthresh,
	.undo_cwnd = const_undo, .set_state = const_set_state,
};

static const struct tcp_congestion_ops __used bbr_subset = {
	.ssthresh = bbr_ssthresh, .min_tso_segs = bbr_min_tso_segs,
	.sndbuf_expand = bbr_sndbuf_expand,
};
