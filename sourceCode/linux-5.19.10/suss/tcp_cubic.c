// SPDX-License-Identifier: GPL-2.0-only
/*
 * TCP CUBIC: Binary Increase Congestion control for TCP v2.3
 * Home page:
 *      http://netsrv.csc.ncsu.edu/twiki/bin/view/Main/BIC
 * This is from the implementation of CUBIC TCP in
 * Sangtae Ha, Injong Rhee and Lisong Xu,
 *  "CUBIC: A New TCP-Friendly High-Speed TCP Variant"
 *  in ACM SIGOPS Operating System Review, July 2008.
 * Available from:
 *  http://netsrv.csc.ncsu.edu/export/cubic_a_new_tcp_2008.pdf
 *
 * CUBIC integrates a new slow start algorithm, called HyStart.
 * The details of HyStart are presented in
 *  Sangtae Ha and Injong Rhee,
 *  "Taming the Elephants: New TCP Slow Start", NCSU TechReport 2008.
 * Available from:
 *  http://netsrv.csc.ncsu.edu/export/hystart_techreport_2008.pdf
 *
 * All testing results are available from:
 * http://netsrv.csc.ncsu.edu/wiki/index.php/TCP_Testing
 *
 * Unless CUBIC is enabled and congestion window is large
 * this behaves the same as the original Reno.
 */

#include <linux/mm.h>
#include <linux/btf.h>
#include <linux/btf_ids.h>
#include <linux/module.h>
#include <linux/math64.h>
#include <net/tcp.h>
/* suss start block	*/
static int suss = 0;
module_param(suss, int, 0644);
MODULE_PARM_DESC(suss, "0=CUBIC, 1=SUSS on port 80, 2=SUSS on all ports");
static int suss_max = 3;
module_param(suss_max, int, 0644);
MODULE_PARM_DESC(suss_max, "max of times the growth factor can be 4");
static bool suss_ada __read_mostly;
module_param(suss_ada, bool, 0644);
MODULE_PARM_DESC(suss_ada, "Enable AdaSUSS (BDP-guided continuous-gain soft-landing)");
static bool suss_rwnd_inflate __read_mostly = true;
module_param(suss_rwnd_inflate, bool, 0644);
MODULE_PARM_DESC(suss_rwnd_inflate, "Legacy SUSS receive-window inflation (always off in AdaSUSS)");
static atomic_t suss_flow_id = ATOMIC_INIT(0);
/* suss end block	*/


#define BICTCP_BETA_SCALE    1024	/* Scale factor beta calculation
					 * max_cwnd = snd_cwnd * beta
					 */
#define	BICTCP_HZ		10	/* BIC HZ 2^10 = 1024 */

/* Two methods of hybrid slow start */
#define HYSTART_ACK_TRAIN	0x1
#define HYSTART_DELAY		0x2

/* Number of delay samples for detecting the increase of delay */
#define HYSTART_MIN_SAMPLES	8
#define HYSTART_DELAY_MIN	(4000U)	/* 4 ms */
#define HYSTART_DELAY_MAX	(16000U)	/* 16 ms */
#define HYSTART_DELAY_THRESH(x)	clamp(x, HYSTART_DELAY_MIN, HYSTART_DELAY_MAX)
/* suss start block	*/
#define SUSS_EXEC_ONE 1024U
#define SUSS_MAX_ROUND 31
#define SUSS_MAX_PROBE_BYTES (1U << 29)
/* suss end block	*/

static int fast_convergence __read_mostly = 1;
static int beta __read_mostly = 717;	/* = 717/1024 (BICTCP_BETA_SCALE) */
static int initial_ssthresh __read_mostly;
static int bic_scale __read_mostly = 41;
static int tcp_friendliness __read_mostly = 1;

static int hystart __read_mostly = 1;
static int hystart_detect __read_mostly = HYSTART_ACK_TRAIN | HYSTART_DELAY;
static int hystart_low_window __read_mostly = 16;
static int hystart_ack_delta_us __read_mostly = 2000;

static u32 cube_rtt_scale __read_mostly;
static u32 beta_scale __read_mostly;
static u64 cube_factor __read_mostly;

/* Note parameters that are used for precomputing scale factors are read-only */
module_param(fast_convergence, int, 0644);
MODULE_PARM_DESC(fast_convergence, "turn on/off fast convergence");
module_param(beta, int, 0644);
MODULE_PARM_DESC(beta, "beta for multiplicative increase");
module_param(initial_ssthresh, int, 0644);
MODULE_PARM_DESC(initial_ssthresh, "initial value of slow start threshold");
module_param(bic_scale, int, 0444);
MODULE_PARM_DESC(bic_scale, "scale (scaled by 1024) value for bic function (bic_scale/1024)");
module_param(tcp_friendliness, int, 0644);
MODULE_PARM_DESC(tcp_friendliness, "turn on/off tcp friendliness");
module_param(hystart, int, 0644);
MODULE_PARM_DESC(hystart, "turn on/off hybrid slow start algorithm");
module_param(hystart_detect, int, 0644);
MODULE_PARM_DESC(hystart_detect, "hybrid slow start detection mechanisms"
		 " 1: packet-train 2: delay 3: both packet-train and delay");
module_param(hystart_low_window, int, 0644);
MODULE_PARM_DESC(hystart_low_window, "lower bound cwnd for hybrid slow start");
module_param(hystart_ack_delta_us, int, 0644);
MODULE_PARM_DESC(hystart_ack_delta_us, "spacing between ack's indicating train (usecs)");

/* BIC TCP Parameters */
struct bictcp {
	u32	cnt;		/* increase cwnd by 1 after ACKs */
	u32	last_max_cwnd;	/* last maximum snd_cwnd */
	u32	last_cwnd;	/* the last snd_cwnd */
	u32	last_time;	/* time when updated last_cwnd */
	u32	bic_origin_point;/* origin point of bic function */
	u32	bic_K;		/* time to origin point
				   from the beginning of the current epoch */
	u32	delay_min;	/* min delay (usec) */
	u32	epoch_start;	/* beginning of an epoch */
	u32	ack_cnt;	/* number of acks */
	u32	tcp_cwnd;	/* estimated tcp cwnd */
	u16	unused;
	u8	sample_cnt;	/* number of samples to decide curr_rtt */
	u8	found;		/* the exit point is found? */
	u32	round_start;	/* beginning of each round */
	u32	end_seq;	/* end_seq of the round */
	u32	last_ack;	/* last time when the ACK spacing is close */
	u32	curr_rtt;	/* the minimum rtt of current round */
/* suss start block	*/
        u32     suss_head_seq;          /* head of the blue part of the data train              */
        u32     suss_tail_seq;          /* tail of the blue part of the data train              */
        u32     suss_round_start_us;    /* the start time of the current round                  */
        u64     suss_round_no   :5,     /* the current round number                             */
                suss_gf         :1,     /* cwnd is quadrupled when suss_gf is one               */
                suss_is_blue    :2,     /* It is 0 if the received ACK is red                   */
                suss_flag       :1,     /* suss_flag=1 means stop EG when cwnd reaches suss_cap */
                suss_cap        :14,    /* it is used in HyStart to stop EG when suss_flag=1    */
                suss_r_minupdate:5,     /* in which round minRTT was updated                    */
                suss_blue_cnt   :12,    /* number of received blue ACKs in the current round    */
                suss_perv_delta_t_bat:18,/* how long did it take to receive the blue ACK train
                                           in the pervious round                                */
                suss_num_of_jump:3,     /* number of pacing period                              */
                suss_unused     :3;
	u32	suss_prev_train_us;
	u32	suss_prev_blue_bytes;
	u32	suss_exec_credit;
	u32	suss_ada_ack_cnt;
/* suss end block	*/
};

static inline void bictcp_reset(struct bictcp *ca)
{
	memset(ca, 0, offsetof(struct bictcp, unused));
	ca->found = 0;
}

static inline u32 bictcp_clock_us(const struct sock *sk)
{
	return tcp_sk(sk)->tcp_mstamp;
}

static inline void bictcp_hystart_reset(struct sock *sk)
{
	struct tcp_sock *tp = tcp_sk(sk);
	struct bictcp *ca = inet_csk_ca(sk);

	ca->round_start = ca->last_ack = bictcp_clock_us(sk);
	ca->end_seq = tp->snd_nxt;
	ca->curr_rtt = ~0U;
	ca->sample_cnt = 0;
}

static void suss_open_round(struct tcp_sock *tp, u8 round, u32 blue_head)
{
	tp->suss_round = round;
	tp->suss_attempt++;
	tp->suss_approved_red_bytes = 0;
	tp->suss_sent_red_bytes = 0;
	tp->suss_pacing_entered = 0;
	tp->suss_red_active = 0;
	if (!tp->suss_ada)
		tp->suss_pacing_owned = 0;
	tp->suss_insuff = 0;
	tp->suss_g4 = 0;
	tp->suss_retry = 0;
	tp->suss_blue_frozen = 0;
	tp->suss_blue_head_seq = blue_head;
	tp->suss_blue_tail_seq = blue_head;
	tp->suss_blue_acked_bytes = 0;
	tp->suss_first_blue_ack_bytes = 0;
}

static void cubictcp_init(struct sock *sk)
{
	struct bictcp *ca = inet_csk_ca(sk);
        struct tcp_sock *tp = tcp_sk(sk);	/* suss line	*/

	bictcp_reset(ca);
/* suss start block	*/
	ca->suss_num_of_jump = 0;
	ca->suss_gf = 1;
	ca->suss_flag = 0;
	ca->suss_cap = 0;
	ca->suss_is_blue = 0;
	ca->suss_blue_cnt = 0;
	ca->suss_perv_delta_t_bat = 0;
	ca->suss_r_minupdate = 0;
	ca->suss_prev_train_us = 0;
	ca->suss_prev_blue_bytes = 0;
	ca->suss_exec_credit = 0;
	ca->suss_ada_ack_cnt = 0;
	tp->suss_ada = READ_ONCE(suss_ada);
	tp->suss_rwnd_inflate = tp->suss_ada ? 0 : READ_ONCE(suss_rwnd_inflate);
	ca->suss_round_no = 1;
	ca->suss_head_seq = tp->snd_nxt;
	ca->suss_tail_seq = tp->snd_nxt + TCP_INIT_CWND * tp->mss_cache - 1;
	tp->suss_state = 10;
	tp->suss_nwin = 0;
	tp->suss_round = 0;
	tp->suss_pacing_entered = 0;
	tp->suss_pacing_owned = 0;
	tp->suss_red_active = 0;
	tp->suss_est_bw_bps = 0;
	tp->suss_blue_rate = 0;
	tp->suss_bdp_pkts = 0;
	if (READ_ONCE(suss) && sk->sk_pacing_status == SK_PACING_NONE &&
	    (READ_ONCE(suss) == 2 ||
	     inet_sk(sk)->inet_sport == htons(80) || inet_sk(sk)->inet_dport == htons(80))) {
		tp->suss_state = 1;
		tp->suss_attempt = 0;
		tp->suss_flow_id = (u32)atomic_inc_return(&suss_flow_id);
		tp->suss_data_end_seq = tp->snd_nxt;
		tp->suss_blue_app_limited = 0;
		if (tp->suss_ada)
			ca->suss_round_no = 2;
		suss_open_round(tp, ca->suss_round_no, tp->snd_nxt);
		pr_info("SUSSmsg id=%u execution_start flow=%u ada=%u inflate=%u sport=%u peer=%u\n",
			tp->suss_msg_id, tp->suss_flow_id, tp->suss_ada,
			tp->suss_rwnd_inflate,
			ntohs(inet_sk(sk)->inet_sport), ntohs(inet_sk(sk)->inet_dport));
	}
/* suss end block	*/

	if (hystart || (tp->suss_ada && tp->suss_round))
		bictcp_hystart_reset(sk);

	if (!hystart && initial_ssthresh)
		tcp_sk(sk)->snd_ssthresh = initial_ssthresh;
}

static void suss_ada_next(struct sock *sk, bool retry);

static void suss_ada_restart(struct sock *sk)
{
	struct tcp_sock *tp = tcp_sk(sk);
	struct bictcp *ca = inet_csk_ca(sk);

	if (!tp->suss_ada || !tp->suss_round)
		return;
	if (tp->suss_blue_head_seq == tp->snd_nxt && !tp->suss_blue_frozen &&
	    !tp->suss_approved_red_bytes)
		return;

	ca->suss_head_seq = tp->snd_nxt;
	if (ca->suss_is_blue != 2) {
		tp->suss_insuff = 1;
		suss_ada_next(sk, true);
	} else if (ca->suss_round_no < SUSS_MAX_ROUND) {
		suss_ada_next(sk, false);
	} else {
		tcp_suss_stop(sk, SUSS_STOP_SLOW_START);
	}
	tp->suss_blue_app_limited = 0;
}

static void cubictcp_cwnd_event(struct sock *sk, enum tcp_ca_event event)
{
	struct tcp_sock *tp = tcp_sk(sk);

	if (event == CA_EVENT_LOSS)
		tcp_suss_stop(sk, SUSS_STOP_LOSS);
	if (event == CA_EVENT_CWND_RESTART || event == CA_EVENT_TX_START) {
		if (!tp->suss_ada && tp->suss_pacing_owned)
			tcp_suss_clock(sk);
		if (event == CA_EVENT_CWND_RESTART ||
		    (tp->suss_blue_app_limited && tp->suss_app_limited_seq == tp->snd_nxt))
			suss_ada_restart(sk);
	}

	if (event == CA_EVENT_TX_START) {
		struct bictcp *ca = inet_csk_ca(sk);
		u32 now = tcp_jiffies32;
		s32 delta;

		delta = now - tcp_sk(sk)->lsndtime;

		/* We were application limited (idle) for a while.
		 * Shift epoch_start to keep cwnd growth to cubic curve.
		 */
		if (ca->epoch_start && delta > 0) {
			ca->epoch_start += delta;
			if (after(ca->epoch_start, now))
				ca->epoch_start = now;
		}
		return;
	}
}

/* calculate the cubic root of x using a table lookup followed by one
 * Newton-Raphson iteration.
 * Avg err ~= 0.195%
 */
static u32 cubic_root(u64 a)
{
	u32 x, b, shift;
	/*
	 * cbrt(x) MSB values for x MSB values in [0..63].
	 * Precomputed then refined by hand - Willy Tarreau
	 *
	 * For x in [0..63],
	 *   v = cbrt(x << 18) - 1
	 *   cbrt(x) = (v[x] + 10) >> 6
	 */
	static const u8 v[] = {
		/* 0x00 */    0,   54,   54,   54,  118,  118,  118,  118,
		/* 0x08 */  123,  129,  134,  138,  143,  147,  151,  156,
		/* 0x10 */  157,  161,  164,  168,  170,  173,  176,  179,
		/* 0x18 */  181,  185,  187,  190,  192,  194,  197,  199,
		/* 0x20 */  200,  202,  204,  206,  209,  211,  213,  215,
		/* 0x28 */  217,  219,  221,  222,  224,  225,  227,  229,
		/* 0x30 */  231,  232,  234,  236,  237,  239,  240,  242,
		/* 0x38 */  244,  245,  246,  248,  250,  251,  252,  254,
	};

	b = fls64(a);
	if (b < 7) {
		/* a in [0..63] */
		return ((u32)v[(u32)a] + 35) >> 6;
	}

	b = ((b * 84) >> 8) - 1;
	shift = (a >> (b * 3));

	x = ((u32)(((u32)v[shift] + 10) << b)) >> 6;

	/*
	 * Newton-Raphson iteration
	 *                         2
	 * x    = ( 2 * x  +  a / x  ) / 3
	 *  k+1          k         k
	 */
	x = (2 * x + (u32)div64_u64(a, (u64)x * (u64)(x - 1)));
	x = ((x * 341) >> 10);
	return x;
}

/*
 * Compute congestion window to use.
 */
static inline void bictcp_update(struct bictcp *ca, u32 cwnd, u32 acked)
{
	u32 delta, bic_target, max_cnt;
	u64 offs, t;

	ca->ack_cnt += acked;	/* count the number of ACKed packets */

	if (ca->last_cwnd == cwnd &&
	    (s32)(tcp_jiffies32 - ca->last_time) <= HZ / 32)
		return;

	/* The CUBIC function can update ca->cnt at most once per jiffy.
	 * On all cwnd reduction events, ca->epoch_start is set to 0,
	 * which will force a recalculation of ca->cnt.
	 */
	if (ca->epoch_start && tcp_jiffies32 == ca->last_time)
		goto tcp_friendliness;

	ca->last_cwnd = cwnd;
	ca->last_time = tcp_jiffies32;

	if (ca->epoch_start == 0) {
		ca->epoch_start = tcp_jiffies32;	/* record beginning */
		ca->ack_cnt = acked;			/* start counting */
		ca->tcp_cwnd = cwnd;			/* syn with cubic */

		if (ca->last_max_cwnd <= cwnd) {
			ca->bic_K = 0;
			ca->bic_origin_point = cwnd;
		} else {
			/* Compute new K based on
			 * (wmax-cwnd) * (srtt>>3 / HZ) / c * 2^(3*bictcp_HZ)
			 */
			ca->bic_K = cubic_root(cube_factor
					       * (ca->last_max_cwnd - cwnd));
			ca->bic_origin_point = ca->last_max_cwnd;
		}
	}

	/* cubic function - calc*/
	/* calculate c * time^3 / rtt,
	 *  while considering overflow in calculation of time^3
	 * (so time^3 is done by using 64 bit)
	 * and without the support of division of 64bit numbers
	 * (so all divisions are done by using 32 bit)
	 *  also NOTE the unit of those veriables
	 *	  time  = (t - K) / 2^bictcp_HZ
	 *	  c = bic_scale >> 10
	 * rtt  = (srtt >> 3) / HZ
	 * !!! The following code does not have overflow problems,
	 * if the cwnd < 1 million packets !!!
	 */

	t = (s32)(tcp_jiffies32 - ca->epoch_start);
	t += usecs_to_jiffies(ca->delay_min);
	/* change the unit from HZ to bictcp_HZ */
	t <<= BICTCP_HZ;
	do_div(t, HZ);

	if (t < ca->bic_K)		/* t - K */
		offs = ca->bic_K - t;
	else
		offs = t - ca->bic_K;

	/* c/rtt * (t-K)^3 */
	delta = (cube_rtt_scale * offs * offs * offs) >> (10+3*BICTCP_HZ);
	if (t < ca->bic_K)                            /* below origin*/
		bic_target = ca->bic_origin_point - delta;
	else                                          /* above origin*/
		bic_target = ca->bic_origin_point + delta;

	/* cubic function - calc bictcp_cnt*/
	if (bic_target > cwnd) {
		ca->cnt = cwnd / (bic_target - cwnd);
	} else {
		ca->cnt = 100 * cwnd;              /* very small increment*/
	}

	/*
	 * The initial growth of cubic function may be too conservative
	 * when the available bandwidth is still unknown.
	 */
	if (ca->last_max_cwnd == 0 && ca->cnt > 20)
		ca->cnt = 20;	/* increase cwnd 5% per RTT */

tcp_friendliness:
	/* TCP Friendly */
	if (tcp_friendliness) {
		u32 scale = beta_scale;

		delta = (cwnd * scale) >> 3;
		while (ca->ack_cnt > delta) {		/* update tcp cwnd */
			ca->ack_cnt -= delta;
			ca->tcp_cwnd++;
		}

		if (ca->tcp_cwnd > cwnd) {	/* if bic is slower than tcp */
			delta = ca->tcp_cwnd - cwnd;
			max_cnt = cwnd / delta;
			if (ca->cnt > max_cnt)
				ca->cnt = max_cnt;
		}
	}

	/* The maximum rate of cwnd increase CUBIC allows is 1 packet per
	 * 2 packets ACKed, meaning cwnd grows at 1.5x per RTT.
	 */
	ca->cnt = max(ca->cnt, 2U);
}
/* suss start block	*/

static void suss_freeze_blue(struct tcp_sock *tp, u32 tail)
{
	tp->suss_blue_tail_seq = after(tail, tp->suss_blue_head_seq) ?
				tail : tp->suss_blue_head_seq;
	tp->suss_blue_frozen = 1;
}

static void suss_ada_next(struct sock *sk, bool retry)
{
	struct tcp_sock *tp = tcp_sk(sk);
	struct bictcp *ca = inet_csk_ca(sk);
	u32 sent = tp->suss_sent_red_bytes;

	tcp_suss_clock(sk);
	if (sent && tp->suss_approved_red_bytes)
		ca->suss_exec_credit += div64_u64((u64)sent * SUSS_EXEC_ONE,
						 tp->suss_approved_red_bytes);
	tcp_suss_round_stats(sk, SUSS_CONTINUE);
	if (!retry)
		ca->suss_round_no++;
	suss_open_round(tp, ca->suss_round_no, ca->suss_head_seq);
	tp->suss_retry = retry;
	ca->suss_is_blue = 0;
	ca->curr_rtt = U32_MAX;
	ca->sample_cnt = 0;
}

/* Legacy SIGCOMM'24 SUSS growth check (used when suss_ada=0 for baseline comparison). */
static u32 suss_legacy_measure_g(struct sock *sk, u32 delta_t_bat, u32 blue_pkts)
{
	struct bictcp *ca = inet_csk_ca(sk);
	u32 round = ca->suss_round_no;
	u32 k = round - ca->suss_r_minupdate;
	u64 rtt_limit = (u64)ca->delay_min * (k + 1) +
			(((u64)ca->delay_min * k) >> 3);
	u32 max_jumps = clamp(READ_ONCE(suss_max), 0, 7);

	if (!delta_t_bat || round < 2 || ca->delay_min < 2)
		return 0;
	if (round == 2)
		return ca->delay_min > 10000 && delta_t_bat < ca->delay_min / 4 ?
		       blue_pkts : 0;
	if (round < max_jumps + 2 && ca->suss_num_of_jump < 7) {
		u32 divisor = ca->suss_perv_delta_t_bat << 1;
		u64 mu, limit;

		if (!divisor)
			return 0;
		mu = div64_u64((u64)delta_t_bat << 11, divisor);
		limit = ((((u64)ca->delay_min + 1) << 9) - 1) >> (round - 2);
		if (mu <= div64_u64(limit, delta_t_bat) &&
		    (u64)ca->curr_rtt * (k + 1) <= rtt_limit)
			return blue_pkts * ((1U << (ca->suss_num_of_jump + 1)) - 1);
	}
	return 0;
}

static bool suss_legacy_schedule(struct sock *sk, u32 extra, u32 previous_red,
				 u32 delta_t_bat, u32 gap_shift, u32 acked)
{
	struct tcp_sock *tp = tcp_sk(sk);
	struct bictcp *ca = inet_csk_ca(sk);
	u32 mss = tp->mss_cache;
	u32 duration = ca->delay_min - (ca->delay_min >> gap_shift);
	u32 half_gap = (ca->delay_min - duration) >> 1;
	u32 bytes, extra_pkts;
	u64 rate;

	if (!extra || !mss || !duration || half_gap <= (delta_t_bat >> 1))
		return false;
	bytes = min_t(u64, (u64)extra * mss, SUSS_MAX_PROBE_BYTES);
	extra_pkts = DIV_ROUND_UP(bytes, mss);
	tp->suss_limit = min_t(u64, tp->snd_cwnd_clamp,
			       (u64)tcp_snd_cwnd(tp) + acked + extra_pkts -
			       min(extra_pkts, previous_red));
	rate = div64_u64((u64)bytes * USEC_PER_SEC, duration);
	tp->suss_rate = min_t(u64, rate, ULONG_MAX - 1);
	if (!tp->suss_rate)
		return false;
	tp->suss_approved_red_bytes = bytes;
	tp->suss_pacing_start_ns = tp->tcp_clock_cache +
				   (u64)(half_gap - (delta_t_bat >> 1)) * NSEC_PER_USEC;
	tp->suss_pacing_end_ns = tp->suss_pacing_start_ns +
				 (u64)duration * NSEC_PER_USEC;
	tp->suss_state = 2;
	pr_info("SUSSmsg id=%u Total amount of %u packets is paced in %u microSec with rate %llu Bps starting from time %llu ns. t=%u Sport=%u limit=%u delta_t_bat=%u\n",
		tp->suss_msg_id, extra_pkts, duration, tp->suss_rate,
		tp->suss_pacing_start_ns, bictcp_clock_us(sk), inet_sk(sk)->inet_sport,
		tp->suss_limit, delta_t_bat);
	return true;
}

static inline u32 suss_ada_delay_thresh(u32 delay_min)
{
	return clamp(delay_min >> 5, 1500U, 4000U);
}

static void suss_ada_soft_land(struct sock *sk, enum tcp_suss_stop_reason reason)
{
	struct tcp_sock *tp = tcp_sk(sk);
	struct bictcp *ca = inet_csk_ca(sk);
	u32 cur_cwnd = tcp_snd_cwnd(tp);
	u32 target = tp->suss_bdp_pkts ? min(cur_cwnd, tp->suss_bdp_pkts) : cur_cwnd;

	if (reason == SUSS_STOP_DELAY)
		target = min(target, max(2U, (cur_cwnd * 85U) / 100U));
	tcp_suss_stop(sk, reason);
	ca->found = 1;
	tp->snd_ssthresh = max(2U, target);
	if (reason == SUSS_STOP_DELAY && cur_cwnd > tp->snd_ssthresh)
		tcp_snd_cwnd_set(tp, tp->snd_ssthresh);
}

static void suss_ada_ack(struct sock *sk, u32 ack, u32 acked)
{
	struct tcp_sock *tp = tcp_sk(sk);
	struct bictcp *ca = inet_csk_ca(sk);
	u32 mss = tp->mss_cache;
	u32 now = bictcp_clock_us(sk);
	u32 blue_bytes, delta, intervals, expected, flight_pkts, cur_cwnd;
	u32 bdp_pkts, target_pkts, w_next, extra_pkts, max_jumps;
	u32 unsent, rwnd, clock_pkts, available, duration, bytes;
	u64 bw_train, bw_cap, bw_deliv, blue_rate, clock_bytes, time_cap;

	if (tp->total_retrans || tp->lost) {
		tcp_suss_stop(sk, SUSS_STOP_LOSS);
		return;
	}
	if (ca->suss_is_blue == 2) {
		if (!after(ack, ca->suss_head_seq))
			return;
		if (ca->suss_round_no == SUSS_MAX_ROUND) {
			tcp_suss_stop(sk, SUSS_STOP_SLOW_START);
			return;
		}
		suss_ada_next(sk, false);
	}
	if (!mss || !after(ack, tp->suss_blue_head_seq))
		return;

	if (!tp->suss_blue_frozen) {
		u32 tail = tp->suss_data_end_seq;

		if (!after(tail, tp->suss_blue_head_seq))
			return;
		suss_freeze_blue(tp, tail);
		ca->suss_head_seq = tp->suss_blue_tail_seq;
		ca->suss_round_start_us = now;
		ca->suss_ada_ack_cnt = 0;
	}

	blue_bytes = tp->suss_blue_tail_seq - tp->suss_blue_head_seq;
	if (tp->app_limited && tp->write_seq == tp->snd_nxt &&
	    tcp_packets_in_flight(tp) < tcp_snd_cwnd(tp)) {
		tp->suss_blue_app_limited = 1;
		tp->suss_app_limited_seq = tp->suss_data_end_seq;
	}
	if (!tp->suss_blue_acked_bytes) {
		tp->suss_first_blue_ack_bytes = min(ack - tp->suss_blue_head_seq,
						    blue_bytes);
		ca->suss_round_start_us = now;
	}
	tp->suss_blue_acked_bytes = min(ack - tp->suss_blue_head_seq, blue_bytes);
	ca->suss_ada_ack_cnt++;
	if (before(ack, tp->suss_blue_tail_seq))
		return;

	intervals = blue_bytes - tp->suss_first_blue_ack_bytes;
	delta = intervals ? min_t(u64, U32_MAX,
		div64_u64((u64)(now - ca->suss_round_start_us) * blue_bytes, intervals)) : 0;
	expected = min_t(u64, SUSS_MAX_PROBE_BYTES,
			 max_t(u64, (u64)TCP_INIT_CWND * mss, ca->suss_prev_blue_bytes));
	if (!delta || ca->suss_ada_ack_cnt < 2 ||
	    blue_bytes < max(4 * mss, expected / 2) ||
	    (tp->suss_blue_app_limited &&
	     after(tp->suss_app_limited_seq, tp->suss_blue_head_seq) &&
	     !after(tp->suss_app_limited_seq, tp->suss_blue_tail_seq))) {
		tp->suss_insuff = 1;
		suss_ada_next(sk, true);
		return;
	}

	ca->suss_is_blue = 2;
	ca->suss_prev_blue_bytes = blue_bytes;
	ca->suss_prev_train_us = delta;

	if (ca->delay_min < 500)
		return;

	flight_pkts = max(1U, blue_bytes / mss);
	cur_cwnd = tcp_snd_cwnd(tp);

	/* Estimate bottleneck bandwidth from flight ACK dispersion, guarded
	 * against ACK compression and cross-checked with kernel delivery rate.
	 */
	bw_train = div64_u64((u64)blue_bytes * USEC_PER_SEC, max(delta, 1U));
	bw_cap = min_t(u64, 1250000000ULL, min(sk->sk_max_pacing_rate, ULONG_MAX - 1));
	bw_train = min(bw_train, bw_cap);

	if (tp->rate_delivered && tp->rate_interval_us && !tp->rate_app_limited) {
		bw_deliv = div64_u64((u64)tp->rate_delivered * mss * USEC_PER_SEC,
				     tp->rate_interval_us);
		if (bw_deliv > bw_train)
			bw_train = min(bw_deliv, bw_cap);
	}

	if (!tp->suss_est_bw_bps)
		tp->suss_est_bw_bps = bw_train;
	else if (bw_train < tp->suss_est_bw_bps)
		tp->suss_est_bw_bps = (tp->suss_est_bw_bps + 3 * bw_train) >> 2;
	else
		tp->suss_est_bw_bps = (tp->suss_est_bw_bps + bw_train) >> 1;

	bdp_pkts = max_t(u32, TCP_INIT_CWND,
			 div64_u64(tp->suss_est_bw_bps * ca->delay_min,
				   (u64)mss * USEC_PER_SEC));
	tp->suss_bdp_pkts = bdp_pkts;
	target_pkts = max_t(u32, TCP_INIT_CWND, (bdp_pkts * 85U) / 100U);

	/* Confirmed queueing delay -> immediate soft landing before drops. */
	if (ca->sample_cnt >= HYSTART_MIN_SAMPLES &&
	    ca->curr_rtt > ca->delay_min + suss_ada_delay_thresh(ca->delay_min)) {
		suss_ada_soft_land(sk, SUSS_STOP_DELAY);
		return;
	}

	/* Reached target BDP smoothly -> hand off cleanly to CUBIC CA. */
	if (cur_cwnd >= target_pkts && flight_pkts >= 16) {
		tcp_suss_stop(sk, SUSS_STOP_BDP);
		ca->found = 1;
		tp->snd_ssthresh = cur_cwnd;
		return;
	}

	/* Full-stage smooth EDT pacing: 1.25x probe rate far from BDP,
	 * tapering to 1.0625x near BDP to prevent shallow-queue microbursts.
	 */
	if (cur_cwnd * 10U >= target_pkts * 7U)
		blue_rate = tp->suss_est_bw_bps + (tp->suss_est_bw_bps >> 4);
	else
		blue_rate = tp->suss_est_bw_bps + (tp->suss_est_bw_bps >> 2);
	blue_rate = min_t(u64, blue_rate, min(sk->sk_max_pacing_rate, ULONG_MAX - 1));
	tcp_suss_set_blue_pacing(sk, blue_rate);

	/* Continuous adaptive gain G in [1.5, 4.0]: close the gap to target_pkts
	 * without overshooting, and never accelerate if flight already fills >50% RTT.
	 */
	max_jumps = clamp(READ_ONCE(suss_max), 1, 7);
	if (delta > ca->delay_min / 2 ||
	    ca->suss_exec_credit >= max_jumps * SUSS_EXEC_ONE)
		return;

	w_next = min_t(u32, target_pkts, 4U * flight_pkts);
	if (w_next <= cur_cwnd + acked)
		return;
	extra_pkts = w_next - (cur_cwnd + acked);

	/* Strict real-rwnd and unsent-backlog realizable budget. */
	unsent = after(tp->write_seq, tp->snd_nxt) ? tp->write_seq - tp->snd_nxt : 0;
	rwnd = after(tcp_wnd_end(tp), tp->snd_nxt) ? tcp_wnd_end(tp) - tp->snd_nxt : 0;
	clock_pkts = cur_cwnd - min(cur_cwnd, tcp_packets_in_flight(tp));
	clock_bytes = ((u64)clock_pkts + acked) * mss;
	available = min(rwnd, unsent);
	available -= min_t(u64, available, clock_bytes);

	duration = max_t(u32, 500U, ca->delay_min - min(ca->delay_min >> 1, delta));
	time_cap = div64_u64(blue_rate * duration, USEC_PER_SEC);
	bytes = min_t(u64, (u64)extra_pkts * mss, SUSS_MAX_PROBE_BYTES);
	bytes = min_t(u64, bytes, min_t(u64, available, time_cap));
	if (bytes < mss || !blue_rate)
		return;

	extra_pkts = DIV_ROUND_UP(bytes, mss);
	tp->suss_limit = min_t(u64, tp->snd_cwnd_clamp,
			       (u64)cur_cwnd + acked + extra_pkts);
	if (tp->suss_limit <= (u64)cur_cwnd + acked)
		return;

	tp->suss_g4 = 1;
	tp->suss_approved_red_bytes = bytes;
	tp->suss_rate = blue_rate;
	tp->suss_pacing_start_ns = tp->tcp_clock_cache;
	tp->suss_pacing_end_ns = tp->tcp_clock_cache + (u64)duration * NSEC_PER_USEC;
	tp->suss_state = 2;
	pr_info("SUSSmsg id=%u AdaSUSS pace pkts=%u bytes=%u bdp=%u target=%u bw=%llu rate=%llu dur=%u dtB=%u\n",
		tp->suss_msg_id, extra_pkts, bytes, bdp_pkts, target_pkts,
		tp->suss_est_bw_bps, blue_rate, duration, delta);
}

static void suss_legacy_ack(struct sock *sk, u32 ack, u32 acked)
{
	struct tcp_sock *tp = tcp_sk(sk);
	struct bictcp *ca = inet_csk_ca(sk);
	u32 mss = tp->mss_cache;
	u32 now = bictcp_clock_us(sk);
	u32 temp1, temp2, temp3, temp5, delta_t_bat, extra;
	u64 temp4;

	if (ca->suss_round_no < clamp(READ_ONCE(suss_max), 0, 7) + ca->suss_num_of_jump)
		tp->suss_nwin = ca->suss_num_of_jump;
	else
		tp->suss_nwin = 0;

	if (ca->suss_flag || !tp->suss_round || !mss)
		return;

	if (ca->suss_is_blue == 2)
		ca->suss_is_blue = 0;
	if (after(ack, ca->suss_head_seq)) {
		u32 head = ca->suss_head_seq;
		u32 tail = tp->suss_data_end_seq;

		if (ca->suss_round_no == SUSS_MAX_ROUND) {
			tcp_suss_stop(sk, SUSS_STOP_SLOW_START);
			return;
		}
		if (tp->suss_sent_red_bytes) {
			u32 red_tail = tp->suss_red_head_seq + tp->suss_sent_red_bytes;

			if (before(head, red_tail)) {
				if (before(head, tp->suss_red_head_seq))
					tail = tp->suss_red_head_seq;
				else
					head = red_tail;
			}
		}
		tcp_suss_clock(sk);
		tcp_suss_round_stats(sk, SUSS_CONTINUE);
		ca->suss_is_blue = 1;
		ca->suss_blue_cnt = 0;
		ca->suss_round_no++;
		ca->suss_round_start_us = now;
		ca->suss_head_seq = tp->snd_nxt;
		suss_open_round(tp, ca->suss_round_no, head);
		suss_freeze_blue(tp, tail);
		pr_info("SUSSmsg id=%u New round %u is started. t=%u Sport=%u c=%u i=%u\n",
			tp->suss_msg_id, ca->suss_round_no, now, inet_sk(sk)->inet_sport,
			tp->snd_cwnd, tcp_packets_in_flight(tp));
	}
	if (after(ack, ca->suss_tail_seq)) {
		u8 jump = ca->suss_num_of_jump;

		ca->suss_is_blue = 2;
		temp1 = TCP_INIT_CWND << min_t(u32, ca->suss_round_no - 1, 14);
		ca->suss_tail_seq = ca->suss_head_seq + temp1 * mss - 1;
		temp2 = now - ca->suss_round_start_us;
		temp3 = ca->suss_blue_cnt << 1;
		temp4 = (u64)temp2 * temp1;
		delta_t_bat = temp3 ? min_t(u64, U32_MAX, div64_u64(temp4, temp3)) : 0;
		pr_info("SUSSmsg id=%u Blue ACK train in round %u is received in %u us. t=%u Sport=%u dtB=%u c=%u i=%u temp3=%u temp4=%llu\n",
			tp->suss_msg_id, ca->suss_round_no, temp2, now,
			inet_sk(sk)->inet_sport, delta_t_bat, tp->snd_cwnd,
			tcp_packets_in_flight(tp), temp3, temp4);
		tp->suss_insuff = !delta_t_bat;
		extra = ca->suss_gf ? suss_legacy_measure_g(sk, delta_t_bat, temp1) : 0;
		if (ca->suss_gf && ca->suss_round_no > 2)
			pr_info("SUSSmsg id=%u Growth factor is measured. t=%u Sport=%u G=%u\n",
				tp->suss_msg_id, now, inet_sk(sk)->inet_sport, extra ? 4 : 2);
		ca->suss_gf = !!extra;
		tp->suss_g4 = !!extra;
		if (!extra && ca->suss_round_no == 2 && delta_t_bat) {
			tcp_suss_stop(sk, SUSS_STOP_FIRST_FLIGHT);
			return;
		}
		temp5 = (temp1 >> 1) * ((1U << jump) - 1);
		if (extra) {
			ca->suss_perv_delta_t_bat = min(delta_t_bat, (1U << 18) - 1);
			if (suss_legacy_schedule(sk, extra, temp5, delta_t_bat,
						 ca->suss_round_no - 1, acked))
				ca->suss_num_of_jump++;
		}
	}
	if (ca->suss_is_blue)
		ca->suss_blue_cnt = min(ca->suss_blue_cnt + acked, 4095U);
	if (!ca->suss_is_blue && tp->suss_state == 2)
		tcp_snd_cwnd_set(tp, tcp_snd_cwnd(tp) -
				 min(acked, tcp_snd_cwnd(tp) - 1));
}

static void cubictcp_cong_avoid(struct sock *sk, u32 ack, u32 acked)
{
	struct tcp_sock *tp = tcp_sk(sk);
	struct bictcp *ca = inet_csk_ca(sk);

	if (tp->suss_round) {
		if (!tcp_in_slow_start(tp))
			tcp_suss_stop(sk, SUSS_STOP_SLOW_START);
		else if (tp->suss_ada)
			suss_ada_ack(sk, ack, acked);
		else
			suss_legacy_ack(sk, ack, acked);
	}

	if (inet_sk(sk)->inet_sport == htons(80))
		pr_info("SUSSmsg@ id=%u t=%llu Sport=%u c=%u i=%u a=%u RTT=%u moRTT=%u minRTT=%u d=%u l=%u tRnd=%u s=%u Bcnt=%u Rnd=%u\n",
			tp->suss_msg_id, tp->tcp_mstamp, inet_sk(sk)->inet_sport,
			tp->snd_cwnd, tcp_packets_in_flight(tp), acked, tp->srtt_us >> 3,
			ca->curr_rtt, ca->delay_min, tp->snd_una - tp->snd_isn, tp->lost,
			ca->round_start, tp->suss_state, ca->suss_blue_cnt, ca->suss_round_no);


	if (!tcp_is_cwnd_limited(sk))
		return;

	if (tcp_in_slow_start(tp)) {
		acked = tcp_slow_start(tp, acked);
		if (!acked)
			return;
	}
	bictcp_update(ca, tcp_snd_cwnd(tp), acked);
	tcp_cong_avoid_ai(tp, ca->cnt, acked);
}

static u32 cubictcp_recalc_ssthresh(struct sock *sk)
{
	const struct tcp_sock *tp = tcp_sk(sk);
	struct bictcp *ca = inet_csk_ca(sk);

	ca->epoch_start = 0;	/* end of epoch */

	/* Wmax and fast convergence */
	if (tcp_snd_cwnd(tp) < ca->last_max_cwnd && fast_convergence)
		ca->last_max_cwnd = (tcp_snd_cwnd(tp) * (BICTCP_BETA_SCALE + beta))
			/ (2 * BICTCP_BETA_SCALE);
	else
		ca->last_max_cwnd = tcp_snd_cwnd(tp);

	return max((tcp_snd_cwnd(tp) * beta) / BICTCP_BETA_SCALE, 2U);
}

static void cubictcp_state(struct sock *sk, u8 new_state)
{
	if (new_state == TCP_CA_Loss) {
		tcp_suss_stop(sk, SUSS_STOP_LOSS);
		bictcp_reset(inet_csk_ca(sk));
		bictcp_hystart_reset(sk);
	}
}

/* Account for TSO/GRO delays.
 * Otherwise short RTT flows could get too small ssthresh, since during
 * slow start we begin with small TSO packets and ca->delay_min would
 * not account for long aggregation delay when TSO packets get bigger.
 * Ideally even with a very small RTT we would like to have at least one
 * TSO packet being sent and received by GRO, and another one in qdisc layer.
 * We apply another 100% factor because @rate is doubled at this point.
 * We cap the cushion to 1ms.
 */
static u32 hystart_ack_delay(const struct sock *sk)
{
	unsigned long rate;

	rate = READ_ONCE(sk->sk_pacing_rate);
	if (!rate)
		return 0;
	return min_t(u64, USEC_PER_MSEC,
		     div64_ul((u64)sk->sk_gso_max_size * 4 * USEC_PER_SEC, rate));
}

static void hystart_update(struct sock *sk, u32 delay)
{
	struct tcp_sock *tp = tcp_sk(sk);
	struct bictcp *ca = inet_csk_ca(sk);
	u32 threshold;

	if (after(tp->snd_una, ca->end_seq))
		bictcp_hystart_reset(sk);

	if (hystart_detect & HYSTART_ACK_TRAIN) {
		u32 now = bictcp_clock_us(sk);
/* suss start block	*/
	u32 temp;
	if(ca->suss_flag == 1 && tp->snd_cwnd > ca->suss_cap)
	{
	    ca->found = 1;
	    printk(KERN_INFO "SUSSmsg id=%u Stop exponential growth (type=3): t=%u Sport=%u cap=%u ssthresh=%u c=%u i=%u", tp->suss_msg_id, now, inet_sk(sk)->inet_sport, ca->suss_cap, tp->snd_ssthresh, tp->snd_cwnd, tcp_packets_in_flight(tp));
	    tcp_suss_stop(sk, SUSS_STOP_TRAIN);
	    if(ca->suss_num_of_jump > 1)
		tp->snd_cwnd = tcp_packets_in_flight(tp);
	    tp->snd_ssthresh = tp->snd_cwnd;
	    return;
	}
	if(ca->suss_flag == 0 && tp->suss_state < 3 && ca->suss_is_blue != 0)
	{
	    if ((s32)(now - ca->last_ack) <= hystart_ack_delta_us)
	    {
		ca->last_ack = now;
		threshold = ca->delay_min + hystart_ack_delay(sk);
		threshold >>= 1;
		temp = (now - ca->round_start) << ca->suss_num_of_jump;
		if (temp > threshold)
		    {
			ca->suss_flag = 1;
			ca->suss_cap = tp->snd_cwnd + (ca->suss_blue_cnt * ((1 << ca->suss_num_of_jump) - 1));
			printk(KERN_INFO "SUSSmsg id=%u Cap is set: t=%u Sport=%u cap=%u ssthresh=%u c=%u i=%u", tp->suss_msg_id, now, inet_sk(sk)->inet_sport, ca->suss_cap, tp->snd_ssthresh, tp->snd_cwnd, tcp_packets_in_flight(tp));                        
		    }
	    }
	}
	if(tp->suss_state == 10)
//-------------------------------------------------
/* suss end block	*/

		/* first detection parameter - ack-train detection */
		if ((s32)(now - ca->last_ack) <= hystart_ack_delta_us) {
			ca->last_ack = now;

			threshold = ca->delay_min + hystart_ack_delay(sk);

			/* Hystart ack train triggers if we get ack past
			 * ca->delay_min/2.
			 * Pacing might have delayed packets up to RTT/2
			 * during slow start.
			 */
			if (sk->sk_pacing_status == SK_PACING_NONE)
				threshold >>= 1;

			if ((s32)(now - ca->round_start) > threshold) {
				ca->found = 1;
/* suss start block	*/
	printk(KERN_INFO "SUSSmsg id=%u Stop exponential growth (type=1): t=%u Sport=%u roundStart=%u ssthresh=%u c=%u i=%u", tp->suss_msg_id, now, inet_sk(sk)->inet_sport, ca->round_start, tp->snd_ssthresh, tp->snd_cwnd, tcp_packets_in_flight(tp));
	if(tp->suss_state < 9)  tp->suss_state = 3; //SUSS_Flg14
/* suss end block	*/
				pr_debug("hystart_ack_train (%u > %u) delay_min %u (+ ack_delay %u) cwnd %u\n",
					 now - ca->round_start, threshold,
					 ca->delay_min, hystart_ack_delay(sk), tcp_snd_cwnd(tp));
				NET_INC_STATS(sock_net(sk),
					      LINUX_MIB_TCPHYSTARTTRAINDETECT);
				NET_ADD_STATS(sock_net(sk),
					      LINUX_MIB_TCPHYSTARTTRAINCWND,
					      tcp_snd_cwnd(tp));
				tp->snd_ssthresh = tcp_snd_cwnd(tp);
			}
		}
	}

	if (hystart_detect & HYSTART_DELAY) {
		/* obtain the minimum delay of more than sampling packets */
		if (ca->curr_rtt > delay)
			ca->curr_rtt = delay;
		if (ca->sample_cnt < HYSTART_MIN_SAMPLES) {
			ca->sample_cnt++;
		} else {
			if (ca->curr_rtt > ca->delay_min +
			    HYSTART_DELAY_THRESH(ca->delay_min >> 3)) {
				ca->found = 1;
/* suss start block	*/
	printk(KERN_INFO "SUSSmsg id=%u Stop exponential growth (type=2): t=%u Sport=%u roundStart=%u ssthresh=%u c=%u i=%u", tp->suss_msg_id, bictcp_clock_us(sk), inet_sk(sk)->inet_sport, ca->round_start, tp->snd_ssthresh, tp->snd_cwnd, tcp_packets_in_flight(tp));
	if(tp->suss_state < 9)
	{
	    tcp_suss_stop(sk, SUSS_STOP_DELAY);
	    if(ca->suss_num_of_jump > 1)
		tp->snd_cwnd = tcp_packets_in_flight(tp);
	}
/* suss end block	*/

				NET_INC_STATS(sock_net(sk),
					      LINUX_MIB_TCPHYSTARTDELAYDETECT);
				NET_ADD_STATS(sock_net(sk),
					      LINUX_MIB_TCPHYSTARTDELAYCWND,
					      tcp_snd_cwnd(tp));
				tp->snd_ssthresh = tcp_snd_cwnd(tp);
			}
		}
	}
}

static void cubictcp_acked(struct sock *sk, const struct ack_sample *sample)
{
	struct tcp_sock *tp = tcp_sk(sk);
	struct bictcp *ca = inet_csk_ca(sk);
	u32 delay;

	/* Some calls are for duplicates without timetamps */
	if (sample->rtt_us < 0)
		return;

	/* Discard delay samples right after fast recovery */
	if (ca->epoch_start && (s32)(tcp_jiffies32 - ca->epoch_start) < HZ)
		return;

	delay = sample->rtt_us;
	if (delay == 0)
		delay = 1;

	/* first time call or link delay decreases */
	if (ca->delay_min == 0 || ca->delay_min > delay)
	{	/* suss line	*/
		ca->delay_min = delay;
                ca->suss_r_minupdate = ca->suss_round_no;	/* suss line	*/
	}	/* suss line	*/

	if (tp->suss_ada && tp->suss_round) {
		/* Collect per-flight RTT samples and react immediately to
		 * confirmed queueing delay on a non-app-limited flight.
		 */
		if (ca->suss_is_blue != 2 ||
		    after(tp->snd_una, ca->suss_head_seq)) {
			ca->curr_rtt = min(ca->curr_rtt, delay);
			if (ca->sample_cnt < HYSTART_MIN_SAMPLES) {
				ca->sample_cnt++;
			} else if (!ca->found && tcp_in_slow_start(tp) && hystart &&
				   (hystart_detect & HYSTART_DELAY) &&
				   tcp_snd_cwnd(tp) >= hystart_low_window &&
				   !tp->suss_blue_app_limited &&
				   ca->curr_rtt > ca->delay_min +
				   suss_ada_delay_thresh(ca->delay_min)) {
				suss_ada_soft_land(sk, SUSS_STOP_DELAY);
			}
		}
		return;
	}

	/* hystart triggers when cwnd is larger than some threshold */
	if (!ca->found && tcp_in_slow_start(tp) && hystart &&
	    tcp_snd_cwnd(tp) >= hystart_low_window)
		hystart_update(sk, delay);
}

static void cubictcp_release(struct sock *sk)
{
	tcp_suss_stop(sk, SUSS_STOP_CLOSE);
}

static struct tcp_congestion_ops cubictcp __read_mostly = {
	.init		= cubictcp_init,
	.release	= cubictcp_release,
	.ssthresh	= cubictcp_recalc_ssthresh,
	.cong_avoid	= cubictcp_cong_avoid,
	.set_state	= cubictcp_state,
	.undo_cwnd	= tcp_reno_undo_cwnd,
	.cwnd_event	= cubictcp_cwnd_event,
	.pkts_acked     = cubictcp_acked,
	.owner		= THIS_MODULE,
	.name		= "cubic",
};

BTF_SET_START(tcp_cubic_check_kfunc_ids)
#ifdef CONFIG_X86
#ifdef CONFIG_DYNAMIC_FTRACE
BTF_ID(func, cubictcp_init)
BTF_ID(func, cubictcp_recalc_ssthresh)
BTF_ID(func, cubictcp_cong_avoid)
BTF_ID(func, cubictcp_state)
BTF_ID(func, cubictcp_cwnd_event)
BTF_ID(func, cubictcp_acked)
#endif
#endif
BTF_SET_END(tcp_cubic_check_kfunc_ids)

static const struct btf_kfunc_id_set tcp_cubic_kfunc_set = {
	.owner     = THIS_MODULE,
	.check_set = &tcp_cubic_check_kfunc_ids,
};

static int __init cubictcp_register(void)
{
	int ret;

	BUILD_BUG_ON(sizeof(struct bictcp) > ICSK_CA_PRIV_SIZE);

	/* Precompute a bunch of the scaling factors that are used per-packet
	 * based on SRTT of 100ms
	 */

	beta_scale = 8*(BICTCP_BETA_SCALE+beta) / 3
		/ (BICTCP_BETA_SCALE - beta);

	cube_rtt_scale = (bic_scale * 10);	/* 1024*c/rtt */

	/* calculate the "K" for (wmax-cwnd) = c/rtt * K^3
	 *  so K = cubic_root( (wmax-cwnd)*rtt/c )
	 * the unit of K is bictcp_HZ=2^10, not HZ
	 *
	 *  c = bic_scale >> 10
	 *  rtt = 100ms
	 *
	 * the following code has been designed and tested for
	 * cwnd < 1 million packets
	 * RTT < 100 seconds
	 * HZ < 1,000,00  (corresponding to 10 nano-second)
	 */

	/* 1/c * 2^2*bictcp_HZ * srtt */
	cube_factor = 1ull << (10+3*BICTCP_HZ); /* 2^40 */

	/* divide by bic_scale and by constant Srtt (100ms) */
	do_div(cube_factor, bic_scale * 10);

	ret = register_btf_kfunc_id_set(BPF_PROG_TYPE_STRUCT_OPS, &tcp_cubic_kfunc_set);
	if (ret < 0)
		return ret;
	return tcp_register_congestion_control(&cubictcp);
}

static void __exit cubictcp_unregister(void)
{
	tcp_unregister_congestion_control(&cubictcp);
}

module_init(cubictcp_register);
module_exit(cubictcp_unregister);

MODULE_AUTHOR("Sangtae Ha, Stephen Hemminger");
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("CUBIC TCP");
MODULE_VERSION("2.3");
