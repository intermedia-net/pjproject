/* 
 * Copyright (C) 2008-2011 Teluu Inc. (http://www.teluu.com)
 * Copyright (C) 2003-2008 Benny Prijono <benny@prijono.org>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA 
 */
#include <pjmedia/rtp.h>
#include <pjmedia/rtcp.h>
#include <pj/log.h>
#include <stdio.h>

#define THIS_FILE   "rtp_test.c"

int rtp_test()
{
    pjmedia_rtp_session rtp;
    FILE *fhnd = fopen("RTP.DAT", "wb");
    const void *rtphdr;
    int hdrlen;

    if (!fhnd)
        return -1;

    pjmedia_rtp_session_init (&rtp, 4, 0x12345678);
    pjmedia_rtp_encode_rtp (&rtp, 4, 0, 0, 160, &rtphdr, &hdrlen);
    if (fwrite (rtphdr, hdrlen, 1, fhnd) != 1) {
        fclose(fhnd);
        return -1;
    }
    fclose(fhnd);
    return 0;
}

enum { SSRC_A = 0x1111, SSRC_B = 0x2222 };

static void ssrc_switch_rx(pjmedia_rtp_session *rtp,
                           pjmedia_rtcp_session *rtcp,
                           pj_uint32_t ssrc, unsigned pt, pj_uint16_t seq,
                           pjmedia_rtp_status *st)
{
    pjmedia_rtp_hdr hdr;
    pjmedia_rtcp_rx_rtp_param prm;

    pj_bzero(&hdr, sizeof(hdr));
    hdr.v = 2;
    hdr.pt = (pj_uint8_t)pt;
    hdr.seq = pj_htons(seq);
    hdr.ts = pj_htonl(seq * 160);
    hdr.ssrc = pj_htonl(ssrc);
    pjmedia_rtp_session_update2(rtp, &hdr, st, PJ_TRUE);

    /* Same as stream.c */
    pjmedia_rtcp_rx_rtp_param_default(&prm);
    prm.seq = seq;
    prm.ts = seq * 160;
    prm.payload = 160;
    prm.discarded = !!st->status.flag.bad;
    prm.ssrc_changed = !!st->status.flag.badssrc;
    pjmedia_rtcp_rx_rtp3(rtcp, &prm);
}

/* Peer goes A -> B -> A. B starts at b_seq. A drops lost_seq and B drops
 * its lost_b'th pkt, if set. With ssrc0 a pkt with SSRC 0 and unknown pt
 * comes before B.
 */
static int ssrc_switch_run(pj_uint16_t b_seq, pj_uint16_t lost_seq,
                           unsigned lost_b, pj_bool_t ssrc0)
{
    pjmedia_rtp_session rtp;
    pjmedia_rtcp_session rtcp;
    pjmedia_rtcp_session_setting setting;
    pjmedia_rtp_status st;
    pjmedia_rtcp_rr *rr;
    void *pkt;
    int len;
    unsigned i, exp_loss = (lost_seq ? 1 : 0) + (lost_b ? 1 : 0);
    pj_uint16_t seq;

    pjmedia_rtp_session_init(&rtp, 0, 0x12345678);
    pjmedia_rtcp_session_setting_default(&setting);
    setting.clock_rate = 8000;
    setting.samples_per_frame = 160;
    setting.ssrc = 0x12345678;
    pjmedia_rtcp_init2(&rtcp, &setting);

    for (seq = 1000; seq < 1100; ++seq) {
        if (seq != lost_seq)
            ssrc_switch_rx(&rtp, &rtcp, SSRC_A, 0, seq, &st);
    }

    /* RR before the switch too, so its interval counters are in use */
    pjmedia_rtcp_build_rtcp(&rtcp, &pkt, &len);

    if (ssrc0)
        ssrc_switch_rx(&rtp, &rtcp, 0, 35, 0, &st);

    for (i = 0; i < 50; ++i) {
        if (lost_b && i == lost_b)
            continue;
        ssrc_switch_rx(&rtp, &rtcp, SSRC_B, 0, (pj_uint16_t)(b_seq + i), &st);
        if (i == 0 && (st.status.flag.bad || st.diff != 1)) {
            PJ_LOG(3, (THIS_FILE, "    first B pkt: bad=%d diff=%d",
                       st.status.flag.bad, st.diff));
            return -10;
        }
    }

    pjmedia_rtcp_build_rtcp(&rtcp, &pkt, &len);
    rr = &((pjmedia_rtcp_rr_pkt*)pkt)->rr;
    if (lost_b && rr->fract_lost == 0) {
        PJ_LOG(3, (THIS_FILE, "    fract_lost=0 after loss on B"));
        return -25;
    }

    for (seq = 1100; seq < 1200; ++seq) {
        ssrc_switch_rx(&rtp, &rtcp, SSRC_A, 0, seq, &st);
        if (seq == 1100 && (st.status.flag.bad || st.diff != 1)) {
            PJ_LOG(3, (THIS_FILE, "    first A pkt back: bad=%d diff=%d",
                       st.status.flag.bad, st.diff));
            return -20;
        }
    }

    if (rtcp.stat.rx.loss != exp_loss || rtcp.stat.rx.discard != 0) {
        PJ_LOG(3, (THIS_FILE, "    loss=%u (expected %u) discard=%u",
                   rtcp.stat.rx.loss, exp_loss, rtcp.stat.rx.discard));
        return -30;
    }

    pjmedia_rtcp_build_rtcp(&rtcp, &pkt, &len);
    rr = &((pjmedia_rtcp_rr_pkt*)pkt)->rr;
    if (rr->fract_lost != 0) {
        PJ_LOG(3, (THIS_FILE, "    fract_lost=%u", rr->fract_lost));
        return -40;
    }

    if (rtcp.stat.rx.jitter.n > 0 && rtcp.stat.rx.jitter.min == -1) {
        PJ_LOG(3, (THIS_FILE, "    jitter min not set"));
        return -50;
    }

    return 0;
}

int rtp_ssrc_switch_test(void)
{
    int rc;

    PJ_LOG(3, (THIS_FILE, "  near seq, no loss"));
    if ((rc = ssrc_switch_run(1500, 0, 0, PJ_FALSE)) != 0)
        return rc - 100;

    PJ_LOG(3, (THIS_FILE, "  far seq, no loss"));
    if ((rc = ssrc_switch_run(40000, 0, 0, PJ_FALSE)) != 0)
        return rc - 200;

    PJ_LOG(3, (THIS_FILE, "  far seq, one loss before switch"));
    if ((rc = ssrc_switch_run(40000, 1050, 0, PJ_FALSE)) != 0)
        return rc - 300;

    PJ_LOG(3, (THIS_FILE, "  B wraps seq, one loss on A and B"));
    if ((rc = ssrc_switch_run(65500, 1050, 40, PJ_FALSE)) != 0)
        return rc - 400;

    PJ_LOG(3, (THIS_FILE, "  SSRC 0 pkt before B"));
    if ((rc = ssrc_switch_run(1986, 0, 0, PJ_TRUE)) != 0)
        return rc - 500;

    return 0;
}
