#include "aa_service.h"

#include <stdlib.h>
#include <string.h>

#include "aa_frame.h"
#include "aa_proto.h"
#include "config.h"
#include "pal_log.h"
#include "pal_net.h"
#include "pal_sync.h"
#include "pal_time.h"
#include "h264_pipe.h"
#include "mic_capture.h"
#include "touch_input.h"

static const char *TAG = "aa_svc";

/* Control-channel message ids beyond what's already in aa_frame.h */
#define AA_MSG_SD_REQUEST          0x0005
#define AA_MSG_SD_RESPONSE         0x0006
#define AA_MSG_CHANNEL_OPEN_REQ    0x0007
#define AA_MSG_CHANNEL_OPEN_RESP   0x0008
#define AA_MSG_PING_REQUEST        0x000b
#define AA_MSG_PING_RESPONSE       0x000c
#define AA_MSG_NAV_FOCUS_REQ       0x000d
#define AA_MSG_NAV_FOCUS_RESP      0x000e
#define AA_MSG_SHUTDOWN_REQ        0x000f   /* ByeByeRequest: phone is leaving on purpose */
#define AA_MSG_SHUTDOWN_RESP       0x0010   /* ByeByeResponse (empty) */
#define AA_MSG_AUDIO_FOCUS_REQ     0x0012
#define AA_MSG_AUDIO_FOCUS_RESP    0x0013

/* Per-channel message ids (HU_*_CHANNEL_MESSAGE in headunit's hu_aap.h).
 * The same numeric tag means different things on different channel kinds —
 * dispatch must check the channel id first, then the message id. */
#define AA_MSG_AV_MEDIA_DATA_TS     0x0000   /* AVMediaWithTimestampIndication */
#define AA_MSG_AV_MEDIA_DATA        0x0001   /* AVMediaIndication (no timestamp) */
#define AA_MSG_AV_MEDIA_SETUP_REQ   0x8000
#define AA_MSG_AV_MEDIA_START_REQ   0x8001   /* AVChannelStartIndication */
#define AA_MSG_AV_MEDIA_SETUP_RESP  0x8003
#define AA_MSG_AV_MEDIA_ACK         0x8004   /* AVMediaAckIndication */
#define AA_MSG_AV_INPUT_OPEN_REQ    0x8005   /* AVInputOpenRequest (mic) */
#define AA_MSG_AV_INPUT_OPEN_RESP   0x8006   /* AVInputOpenResponse (mic) */
#define AA_MSG_AV_VIDEO_FOCUS_REQ   0x8007
#define AA_MSG_AV_VIDEO_FOCUS_IND   0x8008
#define AA_MSG_SENSOR_START_REQ     0x8001
#define AA_MSG_SENSOR_START_RESP    0x8002
#define AA_MSG_SENSOR_EVENT         0x8003
#define AA_MSG_INPUT_EVENT_IND      0x8001
#define AA_MSG_INPUT_BINDING_REQ    0x8002
#define AA_MSG_INPUT_BINDING_RESP   0x8003

/* Buffer sizes — generous since these live on the heap (PSRAM), not the
 * stack. A single AA frame carries at most 64 KiB (16-bit length), so these
 * two bound one frame with room to spare. Logical messages bigger than a
 * frame are fragmented FIRST/MIDDLE/LAST and reassembled by recv_decrypted
 * into per-channel partial buffers that GROW on demand (see PARTIAL_MAX):
 * a fixed reassembly cap has bitten twice — 32 KiB overflowed on the post-
 * BT-handover key-frame burst ("out_buf full (524)"), then 96 KiB on a
 * 2026-09-02 field log ("out_buf full (1564)": a >96 KiB video I-frame five
 * minutes into a session) — and each time the whole AA session dropped. */
#define CIPHER_BUF_SIZE     (96 * 1024)
#define PLAIN_BUF_SIZE      (96 * 1024)
#define SCRATCH_SIZE        8192    /* protobuf scratch */
/* Hard ceiling for one reassembled message. An 800×480 H.264 I-frame is
 * ~100–300 KiB at gearhead's bitrates; anything approaching this is a
 * protocol error, not a big picture. Partial buffers start at PLAIN_BUF_SIZE
 * and double up to here. */
#define PARTIAL_MAX         (2 * 1024 * 1024)

/* ---------- Service Discovery response builder ---------- */

/* Codec frame is 800×480; the phone lays its UI out in
 * (800 - MARGIN_W) × (480 - MARGIN_H) and leaves the rest blank. 0×0 = full frame. */
#define AA_VIDEO_MARGIN_W   0
#define AA_VIDEO_MARGIN_H   0

/* gearhead CENTRES the content inside the codec frame (observed on hardware
 * 2026-09-08 with 200×80 margins, 600×400 area) and expects touch coordinates relative to
 * that content area, not to the frame. We display the full frame, so panel
 * (x, y) → content (x - CONTENT_X, y - CONTENT_Y). */
#define AA_VIDEO_CONTENT_W  (800 - AA_VIDEO_MARGIN_W)
#define AA_VIDEO_CONTENT_H  (480 - AA_VIDEO_MARGIN_H)
#define AA_VIDEO_CONTENT_X  (AA_VIDEO_MARGIN_W / 2)
#define AA_VIDEO_CONTENT_Y  (AA_VIDEO_MARGIN_H / 2)

/* AVChannel{stream_type=VIDEO, available_while_in_call=true,
 *           video_configs=[{resolution=_480p, fps=_30, margin=0×0, dpi=140}]}
 * → bytes.
 *
 * This is what we ask the phone for: _480p, which gearhead renders as
 * 800×480 — a 1:1 match for the panel, so decoded frames go straight to
 * the display with no PPA rescale. (720p was tried once as an "accept me"
 * tier for picky gearhead builds; unnecessary, and it only added a
 * downscale.) The touch channel advertises the same 800×480 so input
 * coordinates line up with the video. */
static size_t build_video_av_channel(uint8_t *out, size_t cap)
{
    /* Inner VideoConfig submessage. VideoResolutionEnum.proto:
     *   NONE=0, _480p=1, _720p=2, _1080p=3
     * gearhead resolves _480p to 800×480 (and NONE/unknown to the same
     * default; see openauto ServiceFactory.cpp). So _480p is effectively
     * the smallest AA video size. The phone streams at 30 fps regardless of
     * our decode rate — gearhead ignores max_unacked (see h264_pipe.c), so
     * pacing comes from the short h264_pipe queue + TCP back-pressure, not
     * from anything advertised here. */
    uint8_t vcfg[32];
    size_t  vp = 0;
    pb_w_uint32(vcfg, sizeof(vcfg), &vp, 1, 1);   /* resolution = _480p (800×480) */
    pb_w_uint32(vcfg, sizeof(vcfg), &vp, 2, 1);   /* fps = _30 (NONE/0 didn't help — phone ignored) */
    /* Margins (tested 2026-09-08 with 200×80 and 0×160): the stream stays
     * 800×480, gearhead centres the smaller UI in the frame and leaves the
     * rest blank; touch must then be reported relative to that content area
     * (see touch_send_event). Back to 0×0 = full frame. */
    pb_w_uint32(vcfg, sizeof(vcfg), &vp, 3, AA_VIDEO_MARGIN_W);   /* margin_width */
    pb_w_uint32(vcfg, sizeof(vcfg), &vp, 4, AA_VIDEO_MARGIN_H);   /* margin_height */
    pb_w_uint32(vcfg, sizeof(vcfg), &vp, 5, 140); /* dpi — typical 480p car */

    size_t pos = 0;
    pb_w_uint32(out, cap, &pos, 1, 3);           /* stream_type = VIDEO */
    pb_w_bool  (out, cap, &pos, 5, true);        /* available_while_in_call */
    pb_w_submsg(out, cap, &pos, 4, vcfg, vp);    /* video_configs (repeated) */
    return pos;
}

/* AVChannel for an audio stream (audio_type 1=SPEECH, 2=SYSTEM, 3=MEDIA).
 * MEDIA uses 48 kHz stereo to match headunit-revived; SPEECH/SYSTEM are
 * 16 kHz mono. */
static size_t build_audio_av_channel(uint8_t *out, size_t cap, uint32_t audio_type)
{
    uint8_t acfg[16];
    size_t  ap = 0;
    if (audio_type == 3 /* MEDIA */) {
        pb_w_uint32(acfg, sizeof(acfg), &ap, 1, 48000); /* sample_rate */
        pb_w_uint32(acfg, sizeof(acfg), &ap, 2, 16);    /* bit_depth */
        pb_w_uint32(acfg, sizeof(acfg), &ap, 3, 2);     /* channel_count */
    } else {
        pb_w_uint32(acfg, sizeof(acfg), &ap, 1, 16000);
        pb_w_uint32(acfg, sizeof(acfg), &ap, 2, 16);
        pb_w_uint32(acfg, sizeof(acfg), &ap, 3, 1);
    }

    size_t pos = 0;
    pb_w_uint32(out, cap, &pos, 1, 1);               /* stream_type = AUDIO */
    pb_w_uint32(out, cap, &pos, 2, audio_type);      /* audio_type */
    pb_w_submsg(out, cap, &pos, 3, acfg, ap);        /* audio_configs */
    pb_w_bool  (out, cap, &pos, 5, true);            /* available_while_in_call */
    return pos;
}

/* InputStreamChannel for the microphone. Required by modern Android Auto —
 * without a MIC channel the phone won't progress past Service Discovery. */
static size_t build_mic_input_channel(uint8_t *out, size_t cap)
{
    uint8_t acfg[12];
    size_t  ap = 0;
    pb_w_uint32(acfg, sizeof(acfg), &ap, 1, 16000);  /* sample_rate */
    pb_w_uint32(acfg, sizeof(acfg), &ap, 2, 16);     /* bit_depth */
    pb_w_uint32(acfg, sizeof(acfg), &ap, 3, 1);      /* channel_count = mono */

    size_t pos = 0;
    pb_w_uint32(out, cap, &pos, 1, 1);               /* stream_type = AUDIO */
    pb_w_submsg(out, cap, &pos, 2, acfg, ap);        /* audio_config (singular) */
    pb_w_bool  (out, cap, &pos, 3, false);           /* available_while_in_call */
    return pos;
}

/* SensorChannel{sensors=[DRIVING_STATUS, NIGHT_DATA, LOCATION]} —
 * matches headunit-revived's set. Phone sometimes refuses to proceed
 * past Service Discovery if LOCATION isn't advertised. */
static size_t build_sensor_channel(uint8_t *out, size_t cap)
{
    static const uint32_t TYPES[] = { 13 /* DRIVING_STATUS */,
                                       10 /* NIGHT_DATA */,
                                        1 /* LOCATION */ };
    size_t pos = 0;
    for (size_t i = 0; i < sizeof(TYPES)/sizeof(TYPES[0]); i++) {
        uint8_t s[4];
        size_t  sp = 0;
        pb_w_uint32(s, sizeof(s), &sp, 1, TYPES[i]);
        pb_w_submsg(out, cap, &pos, 1, s, sp);
    }
    return pos;
}

/* InputChannel{supported_keycodes=[...], touch_screen_config={800,480}}.
 * Gearhead expects at least a few keycodes, otherwise it may decline to
 * open the input channel.
 *
 * Keycode values come from aasdk's ButtonCodeEnum.proto. We advertise the
 * essentials: ENTER, BACK, UP/DOWN/LEFT/RIGHT, SCROLL_WHEEL. */
static const uint32_t INPUT_KEYCODES[] = {
    0x13, /* UP */
    0x14, /* DOWN */
    0x15, /* LEFT */
    0x16, /* RIGHT */
    0x17, /* CENTER (enter) */
    0x04, /* BACK */
    0x52, /* MENU */
    0x54, /* PHONE_HOOK_END */
    0x55, /* PLAY/PAUSE */
    0x57, /* NEXT */
    0x58, /* PREV */
};

static size_t build_input_channel(uint8_t *out, size_t cap)
{
    size_t pos = 0;
    /* supported_keycodes — repeated uint32, field 1, varint each. */
    for (size_t i = 0; i < sizeof(INPUT_KEYCODES)/sizeof(INPUT_KEYCODES[0]); i++) {
        pb_w_uint32(out, cap, &pos, 1, INPUT_KEYCODES[i]);
    }

    /* AA video resolution is determined by VideoResolutionEnum, not these
     * dims. The enum has no value below _480p which gearhead resolves to
     * 800×480 (see openauto ServiceFactory.cpp). So setting smaller numbers
     * here only confuses touch — the video will still arrive at 800×480.
     * Advertise the CONTENT area (frame minus margins): that is the space
     * gearhead lays the UI out in and the space touch_send_event reports in. */
    uint8_t ts[16];
    size_t  tp = 0;
    pb_w_uint32(ts, sizeof(ts), &tp, 1, AA_VIDEO_CONTENT_W);
    pb_w_uint32(ts, sizeof(ts), &tp, 2, AA_VIDEO_CONTENT_H);
    pb_w_submsg(out, cap, &pos, 2, ts, tp);    /* touch_screen_config */
    return pos;
}

/* One ChannelDescriptor with id + nested feature submessage at given field. */
static size_t build_channel_descriptor(uint8_t *out, size_t cap,
                                       uint32_t channel_id,
                                       uint32_t feature_field,
                                       const uint8_t *feature, size_t feature_len)
{
    size_t pos = 0;
    pb_w_uint32(out, cap, &pos, 1, channel_id);
    pb_w_submsg(out, cap, &pos, feature_field, feature, feature_len);
    return pos;
}

/* Minimal 1x1 transparent PNG — 67 bytes. Used as placeholder head-unit
 * icon while we don't have artwork. Phone's SDR request showed it sends
 * three PNG icons (32×32, 64×64, 128×128); newer AAP looks like it
 * expects the head unit to respond with the same shape. */
__attribute__((unused))
static const uint8_t TINY_PNG[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
    0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
    0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41,
    0x54, 0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00,
    0x05, 0x00, 0x01, 0x0D, 0x0A, 0x2D, 0xB4, 0x00,
    0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE,
    0x42, 0x60, 0x82,
};

/* Build a "field 6" sub-message containing our HU UUID. */
__attribute__((unused))
static size_t build_uuid_submsg(uint8_t *out, size_t cap)
{
    size_t pos = 0;
    /* Make up a stable UUID — the actual content doesn't matter to gearhead
     * as far as we know, but it has to be present and well-formed. */
    pb_w_string(out, cap, &pos, 1,
                "00000000-0000-0000-0000-deadbeef0001");
    return pos;
}

/* Mode A: legacy aasdk-style SDR response — the one openauto/headunit-revived
 * use, with a list of channel descriptors and head-unit info strings.
 * Mode B: mirror the new-AAP format we observed in the request — 3 icons,
 * name, brand, UUID submsg. Used as a diagnostic to see if gearhead 1.7
 * is rejecting us because it parses our response with a different proto. */
#define SDR_MODE_LEGACY  1
#define SDR_MODE_NEW     2
#define SDR_MODE         SDR_MODE_LEGACY

#if SDR_MODE == SDR_MODE_NEW
static esp_err_t build_sd_response(uint8_t *out, size_t cap, size_t *out_len)
{
    size_t pos = 0;
    uint8_t scratch[256];
    size_t  sl;

    /* HU identity — same shape gearhead 1.7 sent us in its request. */
    pb_w_bytes(out, cap, &pos, 1, TINY_PNG, sizeof(TINY_PNG));   /* icon 32 */
    pb_w_bytes(out, cap, &pos, 2, TINY_PNG, sizeof(TINY_PNG));   /* icon 64 */
    pb_w_bytes(out, cap, &pos, 3, TINY_PNG, sizeof(TINY_PNG));   /* icon 128 */
    /* Impersonating Mazda Connect to test whether Cakewalk's HU allowlist
     * lets a known-OEM identity through where "espressif/ESP32-P4" is dropped.
     * "Vehicle not found!" in CarSvcDataStorage suggested the (make, model)
     * pair is part of the lookup key. */
    pb_w_string(out, cap, &pos, 4, "Mazda Connect");              /* name */
    pb_w_string(out, cap, &pos, 5, "Mazda");                    /* brand */
    {
        uint8_t uu[64];
        size_t  ul = build_uuid_submsg(uu, sizeof(uu));
        pb_w_submsg(out, cap, &pos, 6, uu, ul);                   /* device id */
    }

    /* Channels — guess at field 7 in the new proto. Order: input,
     * sensor, video, audio*. Same channel descriptor layout as legacy
     * (channel_id + nested feature submsg). */
    sl = build_input_channel(scratch, sizeof(scratch));
    {
        uint8_t cd[128];
        size_t  cdp = build_channel_descriptor(cd, sizeof(cd), 1, 4, scratch, sl);
        pb_w_submsg(out, cap, &pos, 7, cd, cdp);
    }
    sl = build_sensor_channel(scratch, sizeof(scratch));
    {
        uint8_t cd[128];
        size_t  cdp = build_channel_descriptor(cd, sizeof(cd), 2, 2, scratch, sl);
        pb_w_submsg(out, cap, &pos, 7, cd, cdp);
    }
    sl = build_video_av_channel(scratch, sizeof(scratch));
    {
        uint8_t cd[128];
        size_t  cdp = build_channel_descriptor(cd, sizeof(cd), 3, 3, scratch, sl);
        pb_w_submsg(out, cap, &pos, 7, cd, cdp);
    }
#if ENABLE_AUDIO
#if ENABLE_AUDIO_MEDIA
    sl = build_audio_av_channel(scratch, sizeof(scratch), 3 /* MEDIA */);
    {
        uint8_t cd[128];
        size_t  cdp = build_channel_descriptor(cd, sizeof(cd), 4, 3, scratch, sl);
        pb_w_submsg(out, cap, &pos, 7, cd, cdp);
    }
#endif
#if ENABLE_AUDIO_SPEECH
    sl = build_audio_av_channel(scratch, sizeof(scratch), 1 /* SPEECH */);
    {
        uint8_t cd[128];
        size_t  cdp = build_channel_descriptor(cd, sizeof(cd), 5, 3, scratch, sl);
        pb_w_submsg(out, cap, &pos, 7, cd, cdp);
    }
#endif
#if ENABLE_AUDIO_SYSTEM
    sl = build_audio_av_channel(scratch, sizeof(scratch), 2 /* SYSTEM */);
    {
        uint8_t cd[128];
        size_t  cdp = build_channel_descriptor(cd, sizeof(cd), 6, 3, scratch, sl);
        pb_w_submsg(out, cap, &pos, 7, cd, cdp);
    }
#endif
#endif

    /* Legacy car-info strings, shifted up to fields 8-15 to leave 7 for
     * channels. Most will be ignored if the new proto numbers them
     * differently — they cost nothing to include. */
    pb_w_string(out, cap, &pos,  8, "Mazda Connect");  /* car_model */
    pb_w_string(out, cap, &pos,  9, "2024");           /* car_year */
    pb_w_string(out, cap, &pos, 10, "JM1KFADL5R0123456"); /* car_serial (VIN-shaped) */
    pb_w_bool  (out, cap, &pos, 11, true);             /* lhd / driver_pos */
    pb_w_string(out, cap, &pos, 12, "1");              /* sw_build */
    pb_w_string(out, cap, &pos, 13, "1.0");            /* sw_version */
    pb_w_bool  (out, cap, &pos, 14, false);            /* native_media_during_vr */
    pb_w_bool  (out, cap, &pos, 15, false);            /* hide_clock */

    *out_len = pos;
    return ESP_OK;
}

#endif /* SDR_MODE == SDR_MODE_NEW */

#if SDR_MODE == SDR_MODE_LEGACY
static esp_err_t build_sd_response(uint8_t *out, size_t cap, size_t *out_len)
{
    /* Build each channel descriptor first, then assemble the top-level. */
    uint8_t scratch[256];
    size_t  sl;

    uint8_t *p = out;
    size_t   pos = 0;

    /* Top-level scalars. Field numbers match aasdk's ServiceDiscoveryResponse
     * proto. Modern gearhead's *request* uses fields 1-3 for icons and 4-6 for
     * name/brand/UUID — that's a different proto from our response, so the
     * field numbers don't conflict. We respond with the legacy aasdk schema. */
    /* Mazda Connect impersonation — see comment in build_sd_response (NEW). */
    pb_w_string(p, cap, &pos, 2,  "Mazda Connect");           /* head_unit_name */
    pb_w_string(p, cap, &pos, 3,  "Mazda Connect");           /* car_model */
    pb_w_string(p, cap, &pos, 4,  "2024");                    /* car_year */
    pb_w_string(p, cap, &pos, 5,  "JM1KFADL5R0123456");       /* car_serial (VIN-shaped) */
    pb_w_bool  (p, cap, &pos, 6,  true);                      /* left_hand_drive / driver_pos */
    pb_w_string(p, cap, &pos, 7,  "Mazda");                 /* manufacturer / make */
    pb_w_string(p, cap, &pos, 8,  "Mazda Connect");           /* model */
    pb_w_string(p, cap, &pos, 9,  "1");                /* sw_build */
    pb_w_string(p, cap, &pos, 10, "1.0");              /* sw_version */
    pb_w_bool  (p, cap, &pos, 11, false);              /* native media during VR */
    pb_w_bool  (p, cap, &pos, 12, false);              /* hide_clock */

    /* Input channel (id=1) — gearhead opens this first, advertise first. */
    sl = build_input_channel(scratch, sizeof(scratch));
    {
        uint8_t cd[128];
        size_t cdp = build_channel_descriptor(cd, sizeof(cd), 1, 4, scratch, sl);
        pb_w_submsg(p, cap, &pos, 1, cd, cdp);
    }

    /* Sensor channel (id=2) */
    sl = build_sensor_channel(scratch, sizeof(scratch));
    {
        uint8_t cd[256];
        size_t cdp = build_channel_descriptor(cd, sizeof(cd), 2, 2, scratch, sl);
        pb_w_submsg(p, cap, &pos, 1, cd, cdp);
    }

    /* Video channel (id=3) */
    sl = build_video_av_channel(scratch, sizeof(scratch));
    {
        uint8_t cd[256];
        size_t cdp = build_channel_descriptor(cd, sizeof(cd), 3, 3, scratch, sl);
        pb_w_submsg(p, cap, &pos, 1, cd, cdp);
    }

#if ENABLE_AUDIO
#if ENABLE_AUDIO_MEDIA
    /* Media audio (id=4) */
    sl = build_audio_av_channel(scratch, sizeof(scratch), 3 /* MEDIA */);
    {
        uint8_t cd[256];
        size_t cdp = build_channel_descriptor(cd, sizeof(cd), 4, 3, scratch, sl);
        pb_w_submsg(p, cap, &pos, 1, cd, cdp);
    }
#endif

#if ENABLE_AUDIO_SPEECH
    /* Speech audio (id=5) */
    sl = build_audio_av_channel(scratch, sizeof(scratch), 1 /* SPEECH */);
    {
        uint8_t cd[256];
        size_t cdp = build_channel_descriptor(cd, sizeof(cd), 5, 3, scratch, sl);
        pb_w_submsg(p, cap, &pos, 1, cd, cdp);
    }
#endif

#if ENABLE_AUDIO_SYSTEM
    /* System audio (id=6) — beeps, system sounds. openauto advertises this
     * via SystemAudioService; without it gearhead may treat the head unit
     * as audio-incomplete and stall before MediaStartIndication. */
    sl = build_audio_av_channel(scratch, sizeof(scratch), 2 /* SYSTEM */);
    {
        uint8_t cd[256];
        size_t cdp = build_channel_descriptor(cd, sizeof(cd), 6, 3, scratch, sl);
        pb_w_submsg(p, cap, &pos, 1, cd, cdp);
    }
#endif

    /* Microphone — InputStreamChannel sits at field 5 of ChannelDescriptor.
     * Headunit-revived assigns id=7 to MIC; we follow the same numbering so
     * that gearhead's expected channel layout matches. */
    sl = build_mic_input_channel(scratch, sizeof(scratch));
    {
        uint8_t cd[128];
        size_t cdp = build_channel_descriptor(cd, sizeof(cd), 7, 5, scratch, sl);
        pb_w_submsg(p, cap, &pos, 1, cd, cdp);
    }
#endif

    *out_len = pos;
    return ESP_OK;
}
#endif /* SDR_MODE == SDR_MODE_LEGACY */

/* ---------- Encrypted send/recv helpers ---------- */

/* mbedtls SSL state isn't thread-safe — both ssl_read (decrypt path) and
 * ssl_write (encrypt path) mutate the same context (sequence counters,
 * record-layer buffers). The touch poller sends InputEventIndications from
 * its own task in parallel with the main rx loop, so every operation that
 * touches t->ssl goes through this mutex.
 *
 * Without this, decrypt was reading garbage plaintext (manifest as
 * "decrypt: out_buf full" once the 32 KiB plain_buf filled with junk) the
 * moment the touch task issued its first encrypt while main was inside
 * mbedtls_ssl_read.
 *
 * Recursive so the AV ack path can hold it across "is the session still
 * alive?" + send_encrypted (which takes it again): the ack fires from the
 * display task up to a few frames after the recv loop has exited, and the
 * TLS context is freed right after aa_service_run returns. */
static pal_mutex_t s_ssl_mutex;

static void ensure_ssl_mutex(void)
{
    if (!s_ssl_mutex) s_ssl_mutex = pal_mutex_create();
}

static esp_err_t send_encrypted(int sock, aa_tls_t *tls,
                                aa_channel_id_t channel,
                                uint16_t msg_id,
                                const uint8_t *body, size_t body_len,
                                uint8_t *cipher_buf, size_t cipher_cap)
{
    ensure_ssl_mutex();
    /* Hold the ssl mutex across encrypt + frame_send so we don't interleave
     * AA frame bytes on the wire AND so we don't race the recv-loop's
     * ssl_read inside mbedtls. */
    if (!pal_mutex_lock(s_ssl_mutex)) return ESP_FAIL;

    /* plaintext = [msg_id BE16][body]. The high-rate messages here are the AV
     * media acks (~25/s, emitted from the display task) and mic data; those
     * bodies are tiny, so keep them off the heap. Only setup/SD responses pay
     * for an allocation. */
    uint8_t  small_plain[130];
    uint8_t *plain = (body_len <= sizeof(small_plain) - 2)
                         ? small_plain
                         : malloc(2 + body_len);
    if (!plain) {
        pal_mutex_unlock(s_ssl_mutex);
        return ESP_ERR_NO_MEM;
    }
    plain[0] = (uint8_t)(msg_id >> 8);
    plain[1] = (uint8_t)(msg_id & 0xFF);
    if (body_len) memcpy(plain + 2, body, body_len);

    size_t cipher_len = 0;
    esp_err_t err = aa_tls_encrypt(tls, plain, 2 + body_len,
                                   cipher_buf, cipher_cap, &cipher_len);
    if (plain != small_plain) free(plain);
    if (err != ESP_OK) {
        pal_mutex_unlock(s_ssl_mutex);
        return err;
    }

    /* aasdk's "MessageType" field in the flag byte:
     *   - SPECIFIC (0): everything on the Control channel, AND data/focus/
     *     sensor messages on AV/Sensor/Input channels.
     *   - CONTROL  (4): only ChannelOpenRequest/Response (channel-management
     *     messages) on AV/Sensor/Input channels.
     *
     * Earlier this set CONTROL for *every* non-control-channel message,
     * which made gearhead silently drop our MediaSetupResponse and
     * VideoFocusIndication on the video channel. With those dropped, phone
     * never reaches "ready" and never sends AVChannelStartIndication, so
     * H.264 frames never arrive. See aasdk's VideoServiceChannel.cpp:
     * only sendChannelOpenResponse uses MessageType::CONTROL. */
    uint8_t flags = AA_FRAME_FLAG_BULK | AA_FRAME_FLAG_ENCRYPT;
    if (channel != AA_CHANNEL_CONTROL && msg_id == AA_MSG_CHANNEL_OPEN_RESP)
        flags |= AA_FRAME_FLAG_CONTROL;
    /* Per-frame UART logs at ~5-10 ms each are the difference between 30 fps
     * and 10 fps once the video stream is up. Skip logging for the high-rate
     * AV ack we emit on every received media frame, and for ping-pong on the
     * control channel. Everything else (setup, focus, open) is rare enough
     * to keep visible. */
    bool noisy = (msg_id == AA_MSG_AV_MEDIA_ACK) ||
                 (msg_id == AA_MSG_AV_MEDIA_DATA_TS) ||   /* mic PCM, 25/s */
                 (msg_id == AA_MSG_INPUT_EVENT_IND) ||
                 (channel == AA_CHANNEL_CONTROL && msg_id == AA_MSG_PING_RESPONSE);
    if (!noisy) {
        /* One log line per outbound AA message — useful for handshake
         * debugging, just noise once we're projecting. */
        PAL_LOGD(TAG, "tx ch=%d msg=0x%04x plain=%u cipher=%u",
                 channel, msg_id, (unsigned)body_len, (unsigned)cipher_len);
    }
    esp_err_t send_err = aa_frame_send_raw(sock, channel, flags, cipher_buf, cipher_len);
    pal_mutex_unlock(s_ssl_mutex);
    return send_err;
}

/* Per-second timing accumulators for the recv/decrypt path. Logged from
 * recv_decrypted itself so we don't have to thread state through callers. */
static struct {
    uint32_t messages;
    uint32_t frames;       /* AA frames including MIDDLE/LAST fragments */
    uint64_t recv_us;      /* time spent in aa_frame_recv (TCP + lwIP) */
    uint64_t decrypt_us;   /* time spent in aa_tls_decrypt (mbedTLS) */
    int64_t  window_start_us;
} s_recv_stats;

static void recv_stats_log_once_per_second(void)
{
    int64_t now = pal_time_us();
    if (s_recv_stats.window_start_us == 0) {
        s_recv_stats.window_start_us = now;
        return;
    }
    if (now - s_recv_stats.window_start_us < 1000000) return;
    uint32_t m = s_recv_stats.messages;
    uint32_t f = s_recv_stats.frames;
    if (m > 0) {
        /* 1 Hz recv/decrypt timing — only matters when profiling. */
        PAL_LOGD(TAG,
                 "recv: %u msg / %u frames | recv %llu us total "
                 "(%llu us/frame) | decrypt %llu us total (%llu us/frame)",
                 (unsigned)m, (unsigned)f,
                 (unsigned long long)s_recv_stats.recv_us,
                 (unsigned long long)(f ? s_recv_stats.recv_us / f : 0),
                 (unsigned long long)s_recv_stats.decrypt_us,
                 (unsigned long long)(f ? s_recv_stats.decrypt_us / f : 0));
    }
    s_recv_stats.messages   = 0;
    s_recv_stats.frames     = 0;
    s_recv_stats.recv_us    = 0;
    s_recv_stats.decrypt_us = 0;
    s_recv_stats.window_start_us = now;
}

/* Per-channel reassembly state. AAP can interleave fragments across channels:
 * gearhead pushes a video FIRST on ch=3, then sends a small audio BULK on
 * ch=4, then resumes ch=3 with MIDDLE/LAST. aasdk's MessageInStream rejects
 * this as MESSENGER_INTERTWINED_CHANNELS, but real gearhead does it under
 * load (post-BT-handover key-frame burst) — so we accept it and keep one
 * partial buffer per channel. Lazily allocated on the first FIRST seen for
 * that channel; freed in recv_partial_reset on session exit. */
typedef struct {
    bool     active;   /* set on FIRST, cleared on LAST/BULK */
    uint8_t *buf;
    size_t   len;
    size_t   cap;
} partial_msg_t;

#define MAX_AA_CHANNELS 16
static partial_msg_t s_partial[MAX_AA_CHANNELS];

static void recv_partial_reset(void)
{
    for (int i = 0; i < MAX_AA_CHANNELS; i++) {
        free(s_partial[i].buf);
        s_partial[i].buf = NULL;
        s_partial[i].len = 0;
        s_partial[i].cap = 0;
        s_partial[i].active = false;
    }
}

/* Make sure the channel's partial buffer can take `extra` more bytes (a
 * fragment's plaintext is never longer than its ciphertext, so the caller
 * passes the cipher length). Doubles the buffer up to PARTIAL_MAX; the memory
 * comes from PSRAM (malloc > 16 KiB lands there on this config). */
static esp_err_t partial_reserve(partial_msg_t *p, size_t extra, aa_channel_id_t ch)
{
    size_t need = p->len + extra;
    if (need <= p->cap) return ESP_OK;
    if (need > PARTIAL_MAX) {
        PAL_LOGE(TAG, "ch %d message > %u bytes (%u so far) — dropping session",
                 (int)ch, (unsigned)PARTIAL_MAX, (unsigned)p->len);
        return ESP_ERR_NO_MEM;
    }
    size_t new_cap = p->cap ? p->cap : PLAIN_BUF_SIZE;
    while (new_cap < need) new_cap *= 2;
    if (new_cap > PARTIAL_MAX) new_cap = PARTIAL_MAX;
    uint8_t *nb = realloc(p->buf, new_cap);
    if (!nb) {
        PAL_LOGE(TAG, "ch %d partial realloc %u failed", (int)ch, (unsigned)new_cap);
        return ESP_ERR_NO_MEM;
    }
    /* Once per growth step — tells us how big real frames get. */
    PAL_LOGI(TAG, "ch %d reassembly buffer %u -> %u bytes",
             (int)ch, (unsigned)p->cap, (unsigned)new_cap);
    p->buf = nb;
    p->cap = new_cap;
    return ESP_OK;
}

/* Decrypt one logical AA message and return the assembled inner [msg_id][body]
 * through *out_msg / *out_len.
 *
 * BULK frames decrypt straight into the caller's plain_buf (*out_msg points
 * there). Fragmented messages (FIRST → 0..N MIDDLE → LAST) accumulate in the
 * channel's partial buffer, which grows on demand; on LAST *out_msg points
 * INTO that buffer — no copy, and no size cap other than PARTIAL_MAX. The
 * pointer stays valid until the next call (the next FIRST on that channel
 * restarts the buffer), which is fine: every handler consumes the message
 * synchronously and the video path copies into the h264 pipe. Different
 * channels can have partials in flight simultaneously. */
static esp_err_t recv_decrypted(int sock, aa_tls_t *tls,
                                aa_channel_id_t *out_ch,
                                uint8_t *cipher_buf, size_t cipher_cap,
                                uint8_t *plain_buf, size_t plain_cap,
                                const uint8_t **out_msg, size_t *out_len)
{
    *out_msg = plain_buf;
    *out_len = 0;

    while (true) {
        aa_channel_id_t ch;
        uint8_t flags;
        size_t cipher_len;
        int64_t t_recv0 = pal_time_us();
        esp_err_t err = aa_frame_recv(sock, &ch, &flags,
                                      cipher_buf, cipher_cap, &cipher_len);
        s_recv_stats.recv_us += (uint64_t)(pal_time_us() - t_recv0);
        s_recv_stats.frames++;
        if (err != ESP_OK) return err;
        if (!(flags & AA_FRAME_FLAG_ENCRYPT)) {
            PAL_LOGW(TAG, "unexpected plaintext frame post-auth (flags 0x%02x)", flags);
            return ESP_ERR_INVALID_STATE;
        }
        if ((int)ch < 0 || (int)ch >= MAX_AA_CHANNELS) {
            PAL_LOGE(TAG, "channel id %d out of range", (int)ch);
            return ESP_ERR_INVALID_STATE;
        }
        bool is_first = (flags & AA_FRAME_FLAG_FIRST) != 0;
        bool is_last  = (flags & AA_FRAME_FLAG_LAST)  != 0;
        bool is_bulk  = is_first && is_last;

        /* Hold s_ssl_mutex across the decrypt — ssl_read mutates the same
         * SSL context the touch task's ssl_write touches. aa_frame_recv
         * (above) is intentionally outside the mutex so the touch sender
         * can keep firing while we block waiting for the next frame. */
        ensure_ssl_mutex();
        if (!pal_mutex_lock(s_ssl_mutex)) return ESP_FAIL;

        if (is_bulk) {
            int64_t t_dec0 = pal_time_us();
            err = aa_tls_decrypt(tls, cipher_buf, cipher_len,
                                 plain_buf, plain_cap, out_len);
            s_recv_stats.decrypt_us += (uint64_t)(pal_time_us() - t_dec0);
            pal_mutex_unlock(s_ssl_mutex);
            if (err != ESP_OK) return err;
            *out_msg = plain_buf;
            *out_ch = ch;
            s_recv_stats.messages++;
            recv_stats_log_once_per_second();
            return ESP_OK;
        }

        partial_msg_t *p = &s_partial[(int)ch];
        if (is_first) {
            p->len = 0;
            p->active = true;
        } else if (!p->active) {
            pal_mutex_unlock(s_ssl_mutex);
            PAL_LOGE(TAG, "ch %d MIDDLE/LAST without prior FIRST", (int)ch);
            return ESP_ERR_INVALID_STATE;
        }
        /* Plaintext ≤ ciphertext, so reserving cipher_len can never come up
         * short — aa_tls_decrypt's "out_buf full" is unreachable from here. */
        err = partial_reserve(p, cipher_len, ch);
        if (err != ESP_OK) {
            pal_mutex_unlock(s_ssl_mutex);
            p->active = false;
            p->len = 0;
            return err;
        }

        size_t got = 0;
        int64_t t_dec0 = pal_time_us();
        err = aa_tls_decrypt(tls, cipher_buf, cipher_len,
                             p->buf + p->len, p->cap - p->len, &got);
        s_recv_stats.decrypt_us += (uint64_t)(pal_time_us() - t_dec0);
        pal_mutex_unlock(s_ssl_mutex);
        if (err != ESP_OK) return err;
        p->len += got;

        if (is_last) {
            *out_msg = p->buf;
            *out_len = p->len;
            *out_ch = ch;
            p->active = false;
            s_recv_stats.messages++;
            recv_stats_log_once_per_second();
            return ESP_OK;
        }
        /* MIDDLE — keep reading next frame (which may be on any channel). */
    }
}

/* ---------- Message handlers ---------- */

static void log_sd_request(const uint8_t *body, size_t len)
{
    /* Walk fields, print everything we can recognise. The body is much
     * bigger than the documented 2-field aasdk proto — modern gearhead
     * stuffs a lot of capability data in here, hence the verbose dump. */
    size_t pos = 0;
    pb_field_t f;
    PAL_LOGI(TAG, "ServiceDiscoveryRequest %u bytes:", (unsigned)len);
    while (pb_read_field(body, len, &pos, &f)) {
        if (f.wire == 0) {
            PAL_LOGI(TAG, "  field %u (varint) = %llu", (unsigned)f.field, (unsigned long long)f.varint);
        } else if (f.wire == 2) {
            /* Try to print as ASCII if printable, otherwise hex. */
            bool printable = true;
            for (size_t i = 0; i < f.len && i < 80; i++) {
                if (f.p[i] < 0x20 || f.p[i] >= 0x7F) { printable = false; break; }
            }
            if (printable && f.len < 96) {
                char tmp[96];
                memcpy(tmp, f.p, f.len);
                tmp[f.len] = '\0';
                PAL_LOGI(TAG, "  field %u (str %u) = \"%s\"", (unsigned)f.field, (unsigned)f.len, tmp);
            } else {
                PAL_LOGI(TAG, "  field %u (bytes %u):", (unsigned)f.field, (unsigned)f.len);
                PAL_LOG_HEXDUMP(TAG, f.p, f.len > 64 ? 64 : f.len);
            }
        }
    }
}

static esp_err_t handle_sd_request(int sock, aa_tls_t *tls,
                                   const uint8_t *body, size_t body_len,
                                   uint8_t *cipher_buf, size_t cipher_cap,
                                   uint8_t *scratch, size_t scratch_cap)
{
    log_sd_request(body, body_len);

    size_t resp_len;
    esp_err_t err = build_sd_response(scratch, scratch_cap, &resp_len);
    if (err != ESP_OK) return err;
    PAL_LOGI(TAG, "ServiceDiscoveryResponse %u bytes", (unsigned)resp_len);

    return send_encrypted(sock, tls, AA_CHANNEL_CONTROL, AA_MSG_SD_RESPONSE,
                          scratch, resp_len, cipher_buf, cipher_cap);
}

static esp_err_t handle_channel_open(int sock, aa_tls_t *tls,
                                     aa_channel_id_t reply_channel,
                                     const uint8_t *body, size_t body_len,
                                     uint8_t *cipher_buf, size_t cipher_cap)
{
    /* ChannelOpenRequest{ priority=1, channel_id=2 } — log and ack.
     * Response goes back on the SAME channel, with the CONTROL flag set
     * (handled by send_encrypted automatically for non-control channels). */
    size_t pos = 0;
    pb_field_t f;
    uint32_t prio = 0, ch = 0xFF;
    while (pb_read_field(body, body_len, &pos, &f)) {
        if (f.wire == 0) {
            if (f.field == 1) prio = (uint32_t)f.varint;
            else if (f.field == 2) ch = (uint32_t)f.varint;
        }
    }
    PAL_LOGI(TAG, "ChannelOpenRequest channel=%u priority=%u (replying on ch=%d)",
             (unsigned)ch, (unsigned)prio, reply_channel);

    /* ChannelOpenResponse{ status = OK (0) } — field 1, varint. */
    uint8_t resp[4];
    size_t  rp = 0;
    pb_w_uint32(resp, sizeof(resp), &rp, 1, 0 /* STATUS_OK */);
    esp_err_t err = send_encrypted(sock, tls, reply_channel, AA_MSG_CHANNEL_OPEN_RESP,
                                   resp, rp, cipher_buf, cipher_cap);
    if (err != ESP_OK) return err;

    /* Sensor channel: emit DRIVING_STATUS=UNRESTRICTED immediately, mirroring
     * headunit-revived's hu_handle_ChannelOpenRequest behaviour. Some gearhead
     * versions read this *before* sending SensorStartRequest and will stall
     * if it isn't already there. */
    if ((int)reply_channel == 2 /* sensor */) {
        uint8_t evt[8];
        size_t  ep = 0;
        uint8_t inner[4];
        size_t  ip = 0;
        pb_w_uint32(inner, sizeof(inner), &ip, 1, 0 /* UNRESTRICTED */);
        pb_w_submsg(evt, sizeof(evt), &ep, 13 /* driving_status */, inner, ip);
        PAL_LOGI(TAG, "SensorEvent ch=2 DRIVING_STATUS=UNRESTRICTED (post-open)");
        err = send_encrypted(sock, tls, reply_channel, AA_MSG_SENSOR_EVENT,
                             evt, ep, cipher_buf, cipher_cap);
    }
    return err;
}

/* ShutdownRequest (aasdk name; "ByeByeRequest" in gearhead's own logs) is
 * the phone saying it is ending the session ON PURPOSE — the user tapped
 * Exit in Android Auto, or the phone is switching to another car. Everything
 * else that ends a session (a FIN with no ShutdownRequest before it, an RST,
 * a dead link) is a loss the phone did not choose, and the reconnect logic
 * in tcp_server / aa_reconnect pages the phone back for those. Before this
 * was handled, every clean FIN counted as "the user exited", so a session
 * that died with the Wi-Fi link still up (gearhead's own read timeout,
 * gearhead killed by the OS) left the head unit waiting for a Connect tap.
 * Reset at the start of every aa_service_run. */
static volatile int  s_peer_shutdown_reason = -1;

bool aa_service_peer_requested_shutdown(void)
{
    return s_peer_shutdown_reason >= 0;
}

static volatile int s_active_sock = -1;
static aa_tls_t    *s_active_tls  = NULL;

void aa_service_request_disconnect(void)
{
    ensure_ssl_mutex();
    int sock = -1;
    aa_tls_t *tls = NULL;
    if (pal_mutex_lock(s_ssl_mutex)) {
        sock = s_active_sock;
        tls  = s_active_tls;
        if (sock >= 0) {
            s_peer_shutdown_reason = 1; /* user-initiated exit */
        }
        pal_mutex_unlock(s_ssl_mutex);
    }
    if (sock < 0 || !tls) return;

    /* ShutdownRequest { reason = 1 (QUIT) } -> protobuf field 1 varint 1 */
    uint8_t body[2] = { 0x08, 0x01 };
    uint8_t cbuf[128];
    PAL_LOGI(TAG, "local disconnect requested — sending ShutdownRequest (QUIT)");
    (void)send_encrypted(sock, tls, AA_CHANNEL_CONTROL, AA_MSG_SHUTDOWN_REQ,
                         body, sizeof(body), cbuf, sizeof(cbuf));
    shutdown(sock, SHUT_RDWR);
}

static esp_err_t handle_shutdown_request(int sock, aa_tls_t *tls,
                                         const uint8_t *body, size_t body_len,
                                         uint8_t *cipher_buf, size_t cipher_cap)
{
    /* ShutdownRequest{ reason (enum, field 1) } — aasdk knows NONE=0 /
     * QUIT=1; gearhead has a few more (device switch, ...). Logged only. */
    size_t pos = 0;
    pb_field_t f;
    uint64_t reason = 0;
    while (pb_read_field(body, body_len, &pos, &f)) {
        if (f.wire == 0 && f.field == 1) reason = f.varint;
    }
    s_peer_shutdown_reason = (int)reason;
    PAL_LOGI(TAG, "phone sent ShutdownRequest (reason %d) — ending the session, "
                  "not paging it back", (int)reason);
    /* Same as openauto: answer ShutdownResponse, then close from our side. */
    return send_encrypted(sock, tls, AA_CHANNEL_CONTROL, AA_MSG_SHUTDOWN_RESP,
                          NULL, 0, cipher_buf, cipher_cap);
}

static esp_err_t handle_ping(int sock, aa_tls_t *tls,
                             const uint8_t *body, size_t body_len,
                             uint8_t *cipher_buf, size_t cipher_cap)
{
    /* PingRequest has a timestamp (int64, field 1). Echo it back. */
    size_t pos = 0;
    pb_field_t f;
    uint64_t ts = 0;
    while (pb_read_field(body, body_len, &pos, &f)) {
        if (f.wire == 0 && f.field == 1) ts = f.varint;
    }
    uint8_t resp[16];
    size_t  rp = 0;
    pb_w_uint64(resp, sizeof(resp), &rp, 1, ts);
    return send_encrypted(sock, tls, AA_CHANNEL_CONTROL, AA_MSG_PING_RESPONSE,
                          resp, rp, cipher_buf, cipher_cap);
}

/* Send a ChannelOpenRequest on a given channel id. Some newer AAP
 * implementations have the head-unit *initiate* channel opens; we try this
 * once after AudioFocus to see if gearhead is waiting on us. */
__attribute__((unused))
static esp_err_t send_channel_open_request(int sock, aa_tls_t *tls,
                                           uint32_t target_channel,
                                           uint8_t *cipher_buf, size_t cipher_cap)
{
    /* ChannelOpenRequest{ priority=0, channel_id=target } */
    uint8_t body[16];
    size_t  bp = 0;
    pb_w_uint32(body, sizeof(body), &bp, 1, 0);              /* priority */
    pb_w_uint32(body, sizeof(body), &bp, 2, target_channel); /* id */

    /* Sent on the channel being opened. */
    return send_encrypted(sock, tls, (aa_channel_id_t)target_channel,
                          AA_MSG_CHANNEL_OPEN_REQ,
                          body, bp, cipher_buf, cipher_cap);
}

/* Map channel id → channel kind. Tied to the channel layout in build_sd_response:
 *   1 = touch input, 2 = sensor, 3 = video AV, 4 = audio media AV,
 *   5 = audio speech AV, 6 = audio system AV, 7 = mic input-stream. */
typedef enum {
    CH_KIND_UNKNOWN = 0,
    CH_KIND_TOUCH,
    CH_KIND_SENSOR,
    CH_KIND_AV_VIDEO,
    CH_KIND_AV_AUDIO,
    CH_KIND_MIC,
} ch_kind_t;

static ch_kind_t channel_kind(aa_channel_id_t ch)
{
    switch ((int)ch) {
    case 1: return CH_KIND_TOUCH;
    case 2: return CH_KIND_SENSOR;
    case 3: return CH_KIND_AV_VIDEO;
    case 4: return CH_KIND_AV_AUDIO;
    case 5: return CH_KIND_AV_AUDIO;
    case 6: return CH_KIND_AV_AUDIO;
    case 7: return CH_KIND_MIC;
    default: return CH_KIND_UNKNOWN;
    }
}

/* Per-AV-channel session id captured from AVChannelStartIndication. The phone
 * picks a small int32 (typically 0 or 1) when starting media on a channel and
 * expects every AVMediaAckIndication we send back to echo it. Indexed by raw
 * channel id 0..7, so we can directly use ch as the index. */
static int32_t s_av_session[8];

/* AVChannelStartIndication{ session, config }. Phone sends this on the video
 * or audio channel to begin streaming. We don't need to reply, but we MUST
 * remember session — every AVMediaWithTimestampIndication we receive next
 * must be acked with this same session number. */
static void handle_av_start(aa_channel_id_t ch,
                            const uint8_t *body, size_t body_len)
{
    size_t pos = 0;
    pb_field_t f;
    int32_t session = 0;
    uint32_t config = 0;
    while (pb_read_field(body, body_len, &pos, &f)) {
        if (f.wire == 0 && f.field == 1) session = (int32_t)f.varint;
        else if (f.wire == 0 && f.field == 2) config = (uint32_t)f.varint;
    }
    if (ch < 8) s_av_session[ch] = session;
    PAL_LOGI(TAG, "AVChannelStart ch=%d session=%d config=%u",
             ch, (int)session, (unsigned)config);
}

/* Send AVMediaAckIndication{ session, value=1 } on the AV channel to keep the
 * media flow going. Without this, phone fills its max_unacked window (we
 * advertise 1) after a handful of frames and stops sending — observed as
 * "20 frames in 5 seconds, then 43 seconds of silence" before this hook. */
static esp_err_t send_av_media_ack(int sock, aa_tls_t *tls,
                                   aa_channel_id_t ch,
                                   uint8_t *cipher_buf, size_t cipher_cap)
{
    int32_t session = (ch < 8) ? s_av_session[ch] : 0;
    uint8_t body[16];
    size_t  bp = 0;
    /* int32 with positive value encodes identically to uint32 in protobuf
     * varint wire format, so we can reuse pb_w_uint32 here. */
    pb_w_uint32(body, sizeof(body), &bp, 1, (uint32_t)session);
    pb_w_uint32(body, sizeof(body), &bp, 2, 1);
    return send_encrypted(sock, tls, ch, AA_MSG_AV_MEDIA_ACK,
                          body, bp, cipher_buf, cipher_cap);
}

/* Cross-task ack path: h264_pipe's decoder_task fires this after the frame
 * is on screen, so gearhead's max_unacked window paces the phone to our
 * actual decode rate (~22 fps) instead of free-running and back-pressuring
 * us into TCP STALL. Owns its own cipher buffer to avoid racing with the
 * recv-loop's `cipher` scratch. */
#define AV_ACK_CIPHER_SIZE   128

typedef struct {
    int             sock;
    aa_tls_t       *tls;
    aa_channel_id_t ch;
} av_ack_ctx_t;

static av_ack_ctx_t s_av_ack_ctx;
static uint8_t      s_av_ack_cipher[AV_ACK_CIPHER_SIZE];

/* Runs on the display task (h264_pipe's deferred-ack fence) — possibly after
 * the session is gone: on a disconnect the frames still queued in h264_pipe
 * and the display stage keep flowing for ~100-200 ms, and the TLS context is
 * freed by tcp_server right after aa_service_run returns. The liveness check
 * and the send are one critical section on s_ssl_mutex, and the exit path
 * clears ctx->tls under the same mutex, so a late ack is a clean no-op
 * instead of mbedtls_ssl_write on freed memory. */
static esp_err_t av_ack_callback(void *ctx_v)
{
    av_ack_ctx_t *ctx = (av_ack_ctx_t *)ctx_v;
    if (!ctx) return ESP_ERR_INVALID_STATE;
    ensure_ssl_mutex();
    if (!pal_mutex_lock(s_ssl_mutex)) return ESP_FAIL;
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (ctx->tls) {
        err = send_av_media_ack(ctx->sock, ctx->tls, ctx->ch,
                                s_av_ack_cipher, AV_ACK_CIPHER_SIZE);
    }
    pal_mutex_unlock(s_ssl_mutex);
    return err;
}

/* Per-second video-rate counter — tracks AV media bytes/frames coming from
 * the phone so we can sanity-check that 30 fps is actually flowing without
 * leaving per-frame logs on. Called from the AV media path after the ack.
 * Channel-agnostic for now (we only have one video channel). */
static void video_stats_tick(size_t body_len)
{
    static int64_t  window_start_us;
    static uint32_t frames;
    static uint64_t bytes;
    int64_t now = pal_time_us();
    if (window_start_us == 0) window_start_us = now;
    frames += 1;
    bytes  += body_len;
    if (now - window_start_us >= 1000000) {
        /* 1 Hz video throughput — profiling aid. */
        PAL_LOGD(TAG, "video stats: %u frames, %llu KiB in last %llu ms",
                 (unsigned)frames,
                 (unsigned long long)(bytes / 1024),
                 (unsigned long long)((now - window_start_us) / 1000));
        window_start_us = now;
        frames = 0;
        bytes  = 0;
    }
}

/* SensorStartRequest{ type, refresh_interval } → SensorStartResponse{ status=OK }
 * followed by an initial SensorEvent for the requested sensor type.
 *
 * The follow-up event mirrors openauto's SensorService::onSensorStartRequest:
 * gearhead won't start projection until it has seen a baseline DRIVING_STATUS
 * (=UNRESTRICTED) and NIGHT_MODE (=false). Without these the connection sits
 * idle on keepalive pings — exactly what we observed before this fix. */
static esp_err_t handle_sensor_start(int sock, aa_tls_t *tls,
                                     aa_channel_id_t ch,
                                     const uint8_t *body, size_t body_len,
                                     uint8_t *cipher_buf, size_t cipher_cap)
{
    size_t pos = 0;
    pb_field_t f;
    uint32_t type = 0;
    uint64_t interval = 0;
    while (pb_read_field(body, body_len, &pos, &f)) {
        if (f.wire == 0 && f.field == 1) type = (uint32_t)f.varint;
        else if (f.wire == 0 && f.field == 2) interval = f.varint;
    }
    PAL_LOGI(TAG, "SensorStartRequest ch=%d type=%u interval=%llu",
             ch, (unsigned)type, (unsigned long long)interval);

    uint8_t resp[4];
    size_t  rp = 0;
    pb_w_uint32(resp, sizeof(resp), &rp, 1, 0 /* STATUS_OK */);
    esp_err_t err = send_encrypted(sock, tls, ch, AA_MSG_SENSOR_START_RESP,
                                   resp, rp, cipher_buf, cipher_cap);
    if (err != ESP_OK) return err;

    /* SensorEvent for the type just started. Field numbers come from
     * hu.proto: driving_status=13, night_mode=10. */
    uint8_t evt[16];
    size_t  ep = 0;
    if (type == 13 /* DRIVING_STATUS */) {
        uint8_t inner[4];
        size_t  ip = 0;
        pb_w_uint32(inner, sizeof(inner), &ip, 1, 0 /* UNRESTRICTED */);
        pb_w_submsg(evt, sizeof(evt), &ep, 13, inner, ip);
    } else if (type == 10 /* NIGHT_DATA */) {
        uint8_t inner[4];
        size_t  ip = 0;
        pb_w_bool(inner, sizeof(inner), &ip, 1, false);
        pb_w_submsg(evt, sizeof(evt), &ep, 10, inner, ip);
    } else if (type == 1 /* LOCATION */) {
        /* Initial dummy LocationData. openauto skips this (relies on real
         * GPS), but our gearhead seems to wait ~2s after SensorStart(type=1)
         * before continuing — likely it expects at least one location fix.
         * Send accuracy=10000 m to mark "approximate / no real GPS yet". */
        uint8_t loc[16];
        size_t  lp = 0;
        pb_w_uint32(loc, sizeof(loc), &lp, 4, 10000); /* accuracy in mm? mm-deg? phone ignores rough fixes */
        pb_w_submsg(evt, sizeof(evt), &ep, 1 /* location_data */, loc, lp);
    } else {
        return ESP_OK;
    }
    PAL_LOGI(TAG, "SensorEvent ch=%d type=%u (initial)", ch, (unsigned)type);
    return send_encrypted(sock, tls, ch, AA_MSG_SENSOR_EVENT,
                          evt, ep, cipher_buf, cipher_cap);
}

/* BindingRequest{ scan_codes[] } → BindingResponse{ status=OK }. */
static esp_err_t handle_input_binding(int sock, aa_tls_t *tls,
                                      aa_channel_id_t ch,
                                      const uint8_t *body, size_t body_len,
                                      uint8_t *cipher_buf, size_t cipher_cap)
{
    /* scan_codes is `repeated int32` — wire type 0 (one varint per code) or
     * wire type 2 if packed. Just count for the log. */
    size_t pos = 0;
    pb_field_t f;
    int n_codes = 0;
    while (pb_read_field(body, body_len, &pos, &f)) {
        if (f.field != 1) continue;
        if (f.wire == 0) n_codes++;
        else if (f.wire == 2) n_codes += (int)f.len; /* upper bound for packed */
    }
    PAL_LOGI(TAG, "BindingRequest ch=%d scan_codes~%d", ch, n_codes);

    uint8_t resp[4];
    size_t  rp = 0;
    pb_w_uint32(resp, sizeof(resp), &rp, 1, 0 /* STATUS_OK */);
    return send_encrypted(sock, tls, ch, AA_MSG_INPUT_BINDING_RESP,
                          resp, rp, cipher_buf, cipher_cap);
}

/* MediaSetupRequest{ type } → MediaSetupResponse{ media_status=MEDIA_STATUS_2,
 * max_unacked=1, configs=[0] }.
 *
 * `configs` selects which of our advertised configs the channel will use —
 * we only have one (index 0) so that's what we ack. openauto's VideoService
 * AND every AudioService both add_configs(0) unconditionally; without it
 * gearhead waits and just keepalive-pings.
 *
 * For the video channel we also follow openauto's flow: immediately after
 * the setup response, push VideoFocusIndication{FOCUSED, unrequested=false}
 * so gearhead knows the head unit has the screen ready. Without this push
 * gearhead never sends MediaStartIndication and projection never begins. */
static esp_err_t handle_av_setup(int sock, aa_tls_t *tls,
                                 aa_channel_id_t ch,
                                 const uint8_t *body, size_t body_len,
                                 uint8_t *cipher_buf, size_t cipher_cap)
{
    size_t pos = 0;
    pb_field_t f;
    uint32_t type = 0;
    while (pb_read_field(body, body_len, &pos, &f)) {
        if (f.wire == 0 && f.field == 1) type = (uint32_t)f.varint;
    }
    PAL_LOGI(TAG, "MediaSetupRequest ch=%d type=%u", ch, (unsigned)type);

    uint8_t resp[12];
    size_t  rp = 0;
    pb_w_uint32(resp, sizeof(resp), &rp, 1, 2 /* MEDIA_STATUS_2 */);
    pb_w_uint32(resp, sizeof(resp), &rp, 2, 1 /* max_unacked — controls how
        many frames the phone keeps in flight before waiting for our acks.
        Each in-flight frame is ~33 ms of touch→video lag (we ack after
        display, so phone paces to our decode rate via this window).
        1 = strict ping-pong: phone sends one frame, waits for our ack,
        sends the next. Minimal touch→video lag and no h264_pipe queue
        pressure (we'll never see push blocked on full queue). Risk:
        FRAMER_WRITER_STALL on the phone if our ack is late by >5-10 s
        — but with the current ack-after-display path acks fire every
        ~67 ms (display rate) and shouldn't approach that bound. */);
    pb_w_uint32(resp, sizeof(resp), &rp, 3, 0 /* configs[0] = use config 0 */);
    esp_err_t err = send_encrypted(sock, tls, ch, AA_MSG_AV_MEDIA_SETUP_RESP,
                                   resp, rp, cipher_buf, cipher_cap);
    if (err != ESP_OK) return err;

    /* Audio media channel (ch=4): right after MediaSetupResponse, push an
     * UNSOLICITED AudioFocusResponse{state=GAIN} on the control channel.
     *
     * Phone-side gearhead log evidence: after the initial AudioFocusRequest
     * type=RELEASE → state=LOSS exchange, gearhead logs
     *   "CAR.AUDIO.CHANNEL: disabling stream: MEDIA, had focus: false"
     * and the projection stalls at PROJECTION_WINDOW_MANAGER_STARTING.
     *
     * Mazda/openauto get away without this because their AudioManager
     * actually grants focus asynchronously and the AudioFocusHappened
     * callback then sends the GAIN response. We have no real audio manager,
     * so we emit it ourselves once the audio media channel is configured —
     * at that point the head unit is "ready to play media". gearhead checks
     * `unsolicitedResponse=true` and re-enables the MEDIA stream. */
    if ((int)ch == 4 /* audio media */) {
        uint8_t af[4];
        size_t  ap = 0;
        pb_w_uint32(af, sizeof(af), &ap, 1, 1 /* AUDIO_FOCUS_STATE_GAIN */);
        PAL_LOGI(TAG, "AudioFocusResponse GAIN (unsolicited, post-media-setup)");
        err = send_encrypted(sock, tls, AA_CHANNEL_CONTROL,
                             AA_MSG_AUDIO_FOCUS_RESP,
                             af, ap, cipher_buf, cipher_cap);
        if (err != ESP_OK) return err;
    }

    /* Video channel: push VideoFocus{mode=FOCUSED, unrequested=false}.
     * Despite us emitting it without a prior VideoFocusRequest, openauto's
     * VideoService.cpp always sets unrequested=false — gearhead uses this
     * field as the gate that finally triggers AVChannelStartIndication and
     * starts streaming H.264. unrequested=true makes it sit and wait. */
    if (channel_kind(ch) == CH_KIND_AV_VIDEO) {
        uint8_t vf[8];
        size_t  vp = 0;
        pb_w_uint32(vf, sizeof(vf), &vp, 1, 1 /* VIDEO_FOCUS_MODE_FOCUSED */);
        pb_w_bool  (vf, sizeof(vf), &vp, 2, false);
        PAL_LOGI(TAG, "VideoFocus ch=%d FOCUSED unrequested=false", ch);
        err = send_encrypted(sock, tls, ch, AA_MSG_AV_VIDEO_FOCUS_IND,
                             vf, vp, cipher_buf, cipher_cap);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

static esp_err_t handle_audio_focus(int sock, aa_tls_t *tls,
                                    const uint8_t *body, size_t body_len,
                                    uint8_t *cipher_buf, size_t cipher_cap)
{
    /* AudioFocusType: NONE=0, GAIN=1, GAIN_TRANSIENT=2, GAIN_NAVI=3, RELEASE=4
     * AudioFocusState: NONE=0, GAIN=1, ..., LOSS=3, ... */
    size_t pos = 0;
    pb_field_t f;
    uint32_t type = 0;
    while (pb_read_field(body, body_len, &pos, &f)) {
        if (f.wire == 0 && f.field == 1) type = (uint32_t)f.varint;
    }

    /* RELEASE(4) → LOSS(3), else → GAIN(1). Confirmed by experiment:
     * answering GAIN to a RELEASE makes gearhead spam AudioFocusRequest at
     * ~30 ms intervals because the response contradicts the request's intent.
     * LOSS keeps the phone quiet — that's the wire-correct mapping. */
    uint32_t state = (type == 4) ? 3 /* LOSS */ : 1 /* GAIN */;
    PAL_LOGI(TAG, "AudioFocusRequest type=%u → state=%u", (unsigned)type, (unsigned)state);

    uint8_t resp[4];
    size_t  rp = 0;
    pb_w_uint32(resp, sizeof(resp), &rp, 1, state);
    return send_encrypted(sock, tls, AA_CHANNEL_CONTROL,
                          AA_MSG_AUDIO_FOCUS_RESP,
                          resp, rp, cipher_buf, cipher_cap);
}

static esp_err_t handle_nav_focus(int sock, aa_tls_t *tls,
                                  const uint8_t *body, size_t body_len,
                                  uint8_t *cipher_buf, size_t cipher_cap)
{
    (void)body; (void)body_len;
    /* NavigationFocusResponse{ type = 2 (NAVIGATION) } — close enough for handshake. */
    uint8_t resp[4];
    size_t  rp = 0;
    pb_w_uint32(resp, sizeof(resp), &rp, 1, 2);
    return send_encrypted(sock, tls, AA_CHANNEL_CONTROL, AA_MSG_NAV_FOCUS_RESP,
                          resp, rp, cipher_buf, cipher_cap);
}

/* ---------- Touch input bridge ---------- */

/* Context shared with touch_input's polling task. Captured at the top of
 * aa_service_run, cleared on exit. The cipher buffer is dedicated to the
 * touch sender so encrypt scratch doesn't collide with the main loop's
 * outgoing buffer; size only needs to fit a tiny InputEventIndication
 * (≤ ~32 plaintext bytes), but we round up to a comfortable margin. */
#define TOUCH_CIPHER_SIZE   256

typedef struct {
    int        sock;
    aa_tls_t  *tls;
    uint8_t   *cipher;
} touch_send_ctx_t;

static esp_err_t touch_send_event(uint64_t timestamp_us,
                                  touch_action_t action,
                                  uint16_t x, uint16_t y,
                                  void *ctx_v)
{
    touch_send_ctx_t *ctx = (touch_send_ctx_t *)ctx_v;
    if (!ctx || !ctx->tls || !ctx->cipher) return ESP_ERR_INVALID_STATE;

    /* Frame (800×480) → content-area coordinates. A press that starts on the
     * blank margin is swallowed together with the rest of that gesture; a
     * drag that started inside and wanders out is clamped to the edge so the
     * phone still sees the RELEASE and never gets a stuck pointer. */
    static bool s_gesture_ignored = false;
    int cx = (int)x - AA_VIDEO_CONTENT_X;
    int cy = (int)y - AA_VIDEO_CONTENT_Y;
    bool inside = cx >= 0 && cy >= 0 &&
                  cx < AA_VIDEO_CONTENT_W && cy < AA_VIDEO_CONTENT_H;
    if (action == TOUCH_ACTION_PRESS) s_gesture_ignored = !inside;
    if (s_gesture_ignored) return ESP_OK;
    if (cx < 0) cx = 0; else if (cx >= AA_VIDEO_CONTENT_W) cx = AA_VIDEO_CONTENT_W - 1;
    if (cy < 0) cy = 0; else if (cy >= AA_VIDEO_CONTENT_H) cy = AA_VIDEO_CONTENT_H - 1;
    x = (uint16_t)cx;
    y = (uint16_t)cy;

    /* TouchEvent { repeated TouchLocation touch_location = 1;
     *              uint32 action_index = 2;
     *              TouchAction touch_action = 3; }
     * TouchLocation { uint32 x = 1; uint32 y = 2; uint32 pointer_id = 3; } */
    uint8_t loc[12];
    size_t  lp = 0;
    pb_w_uint32(loc, sizeof(loc), &lp, 1, x);
    pb_w_uint32(loc, sizeof(loc), &lp, 2, y);
    pb_w_uint32(loc, sizeof(loc), &lp, 3, 0 /* pointer_id */);

    uint8_t te[24];
    size_t  tp = 0;
    pb_w_submsg(te, sizeof(te), &tp, 1, loc, lp);
    pb_w_uint32(te, sizeof(te), &tp, 2, 0 /* action_index */);
    pb_w_uint32(te, sizeof(te), &tp, 3, (uint32_t)action);

    /* InputEventIndication { uint64 timestamp = 1;
     *                         int32 disp_channel = 2;
     *                         TouchEvent touch_event = 3; } */
    uint8_t body[48];
    size_t  bp = 0;
    pb_w_uint64(body, sizeof(body), &bp, 1, timestamp_us);
    pb_w_uint32(body, sizeof(body), &bp, 2, 0 /* disp_channel */);
    pb_w_submsg(body, sizeof(body), &bp, 3, te, tp);

    /* Channel id 1 = touch input, see channel_kind. */
    return send_encrypted(ctx->sock, ctx->tls, (aa_channel_id_t)1,
                          AA_MSG_INPUT_EVENT_IND,
                          body, bp, ctx->cipher, TOUCH_CIPHER_SIZE);
}

esp_err_t aa_service_send_multitouch(uint64_t timestamp_us,
                                     uint32_t action,
                                     uint32_t action_index,
                                     const aa_touch_pt_t *pts,
                                     size_t count)
{
    if (!pts || count == 0) return ESP_ERR_INVALID_ARG;
    if (count > 4) count = 4;

    ensure_ssl_mutex();
    int sock = -1;
    aa_tls_t *tls = NULL;
    if (pal_mutex_lock(s_ssl_mutex)) {
        sock = s_active_sock;
        tls  = s_active_tls;
        pal_mutex_unlock(s_ssl_mutex);
    }
    if (sock < 0 || !tls) return ESP_ERR_INVALID_STATE;

    uint8_t te[96];
    size_t  tp = 0;
    for (size_t i = 0; i < count; i++) {
        int cx = (int)pts[i].x - AA_VIDEO_CONTENT_X;
        int cy = (int)pts[i].y - AA_VIDEO_CONTENT_Y;
        if (cx < 0) cx = 0; else if (cx >= AA_VIDEO_CONTENT_W) cx = AA_VIDEO_CONTENT_W - 1;
        if (cy < 0) cy = 0; else if (cy >= AA_VIDEO_CONTENT_H) cy = AA_VIDEO_CONTENT_H - 1;

        uint8_t loc[16];
        size_t  lp = 0;
        pb_w_uint32(loc, sizeof(loc), &lp, 1, (uint32_t)cx);
        pb_w_uint32(loc, sizeof(loc), &lp, 2, (uint32_t)cy);
        pb_w_uint32(loc, sizeof(loc), &lp, 3, (uint32_t)pts[i].id);
        pb_w_submsg(te, sizeof(te), &tp, 1, loc, lp);
    }
    if (action_index >= count) action_index = 0;
    pb_w_uint32(te, sizeof(te), &tp, 2, action_index);
    pb_w_uint32(te, sizeof(te), &tp, 3, action);

    uint8_t body[128];
    size_t  bp = 0;
    pb_w_uint64(body, sizeof(body), &bp, 1, timestamp_us);
    pb_w_uint32(body, sizeof(body), &bp, 2, 0 /* disp_channel */);
    pb_w_submsg(body, sizeof(body), &bp, 3, te, tp);

    uint8_t cbuf[TOUCH_CIPHER_SIZE];
    return send_encrypted(sock, tls, (aa_channel_id_t)1,
                          AA_MSG_INPUT_EVENT_IND,
                          body, bp, cbuf, sizeof(cbuf));
}

/* ---------- Microphone bridge (AV input channel 7) ---------- */

/* gearhead opens the mic with AVInputOpenRequest{open=true} when a voice
 * session starts (mic button / Assistant on the phone) and closes it with
 * open=false. While open we stream 16 kHz mono PCM as
 * AVMediaWithTimestampIndication on the same channel — the message the
 * phone uses for video towards us, mirrored: 8-byte big-endian µs
 * timestamp, then the raw payload. The phone acks every chunk with
 * AVMediaAckIndication. openauto ignores those acks and streams at
 * capture rate, so they only serve as a liveness signal here: once the
 * phone has acked at least once, more than ~1 s of unacked audio means it
 * stopped listening and we drop chunks instead of piling into the TCP
 * send buffer (a blocked send() here would stall the recv loop behind
 * s_ssl_mutex). A phone that never acks at all is streamed to regardless. */
#define MIC_CIPHER_SIZE      2048
#define MIC_MAX_OUTSTANDING  25   /* chunks of 40 ms ≈ 1 s */

typedef struct {
    int             sock;
    aa_tls_t       *tls;
    aa_channel_id_t ch;
    bool            open;
    uint32_t        sent;
    uint32_t        acked;      /* bumped from the recv loop — atomics */
    uint32_t        dropped;
    uint32_t        send_fail;
} mic_ctx_t;

static mic_ctx_t s_mic_ctx;
static uint8_t   s_mic_cipher[MIC_CIPHER_SIZE];
static uint8_t   s_mic_body[8 + MIC_CAPTURE_CHUNK_SAMPLES * sizeof(int16_t)];

/* Runs on the mic capture task. Same discipline as av_ack_callback: the
 * liveness check and the send are one critical section on s_ssl_mutex, and
 * the session exit path clears ctx->tls under the same mutex, so a chunk
 * that races the teardown is a clean no-op. */
static void mic_pcm_cb(const int16_t *pcm, size_t samples,
                       uint64_t timestamp_us, void *ctx_v)
{
    mic_ctx_t *ctx = (mic_ctx_t *)ctx_v;
    if (!ctx) return;
    ensure_ssl_mutex();
    if (!pal_mutex_lock(s_ssl_mutex)) return;
    if (!ctx->open || !ctx->tls) {
        pal_mutex_unlock(s_ssl_mutex);
        return;
    }
    uint32_t acked = __atomic_load_n(&ctx->acked, __ATOMIC_RELAXED);
    if (acked > 0 && ctx->sent - acked > MIC_MAX_OUTSTANDING) {
        if (ctx->dropped++ == 0) {
            PAL_LOGW(TAG, "mic: phone stopped acking (%u sent / %u acked) — dropping",
                     (unsigned)ctx->sent, (unsigned)acked);
        }
        pal_mutex_unlock(s_ssl_mutex);
        return;
    }

    size_t pcm_bytes = samples * sizeof(int16_t);
    if (pcm_bytes > sizeof(s_mic_body) - 8) pcm_bytes = sizeof(s_mic_body) - 8;
    for (int i = 0; i < 8; i++) {
        s_mic_body[i] = (uint8_t)(timestamp_us >> (56 - 8 * i));
    }
    memcpy(s_mic_body + 8, pcm, pcm_bytes);
    esp_err_t err = send_encrypted(ctx->sock, ctx->tls, ctx->ch,
                                   AA_MSG_AV_MEDIA_DATA_TS,
                                   s_mic_body, 8 + pcm_bytes,
                                   s_mic_cipher, MIC_CIPHER_SIZE);
    if (err == ESP_OK) {
        ctx->sent++;
    } else if (ctx->send_fail++ < 3) {
        PAL_LOGW(TAG, "mic: send failed: %s", esp_err_to_name(err));
    }
    pal_mutex_unlock(s_ssl_mutex);
}

/* AVInputOpenRequest{ open=1, anc=2, ec=3, max_unacked=4 }
 *   → AVInputOpenResponse{ session=1, value=2 }.
 * `value` follows openauto: 0 = OK (opened, or closed), 1 = open failed.
 * session is always 0 — the phone never sends AVChannelStart on this
 * channel, and openauto answers with a constant 0 as well. */
static esp_err_t handle_av_input_open(int sock, aa_tls_t *tls,
                                      aa_channel_id_t ch,
                                      const uint8_t *body, size_t body_len,
                                      uint8_t *cipher_buf, size_t cipher_cap)
{
    size_t pos = 0;
    pb_field_t f;
    bool open = false, anc = false, ec = false;
    uint32_t max_unacked = 0;
    while (pb_read_field(body, body_len, &pos, &f)) {
        if (f.wire != 0) continue;
        switch (f.field) {
        case 1: open = f.varint != 0; break;
        case 2: anc  = f.varint != 0; break;
        case 3: ec   = f.varint != 0; break;
        case 4: max_unacked = (uint32_t)f.varint; break;
        default: break;
        }
    }
    PAL_LOGI(TAG, "AVInputOpenRequest ch=%d open=%d anc=%d ec=%d max_unacked=%u",
             ch, (int)open, (int)anc, (int)ec, (unsigned)max_unacked);

    uint32_t value = 0;
    ensure_ssl_mutex();
    if (open) {
        /* Re-open while running: restart so the counters and the session
         * pointer are fresh. stop() joins the capture task, so nothing
         * touches s_mic_ctx while we rewrite it. */
        mic_capture_stop();
        if (pal_mutex_lock(s_ssl_mutex)) {
            s_mic_ctx = (mic_ctx_t){ .sock = sock, .tls = tls, .ch = ch, .open = true };
            pal_mutex_unlock(s_ssl_mutex);
        }
        esp_err_t e = mic_capture_start(mic_pcm_cb, &s_mic_ctx);
        if (e != ESP_OK) {
            PAL_LOGW(TAG, "mic open failed: %s", esp_err_to_name(e));
            s_mic_ctx.open = false;
            value = 1;
        }
    } else {
        if (pal_mutex_lock(s_ssl_mutex)) {
            s_mic_ctx.open = false;
            pal_mutex_unlock(s_ssl_mutex);
        }
        mic_capture_stop();
        PAL_LOGI(TAG, "mic closed: sent=%u acked=%u dropped=%u",
                 (unsigned)s_mic_ctx.sent,
                 (unsigned)__atomic_load_n(&s_mic_ctx.acked, __ATOMIC_RELAXED),
                 (unsigned)s_mic_ctx.dropped);
    }

    uint8_t resp[8];
    size_t  rp = 0;
    pb_w_uint32(resp, sizeof(resp), &rp, 1, 0 /* session */);
    pb_w_uint32(resp, sizeof(resp), &rp, 2, value);
    return send_encrypted(sock, tls, ch, AA_MSG_AV_INPUT_OPEN_RESP,
                          resp, rp, cipher_buf, cipher_cap);
}

/* ---------- Periodic IDR request ----------
 *
 * Empirically gearhead almost never emits a key frame on its own: in one
 * 5-min capture we saw exactly one IDR at session start and the next only
 * after the phone screen idled for 2 min and resumed. That makes our ring-
 * overflow recovery (drop until next IDR) impractical — recovery would
 * stall for minutes. The known-working trick from openauto-land is to push
 * an unsolicited VideoFocusIndication{FOCUSED, unrequested=true}: phone
 * treats it as "head unit wants a fresh paint" and emits a new IDR. We do
 * this on a 1 s timer to give recovery a tight resync window and to keep
 * the stream "self-correcting" even without explicit overflow handling. */
#define IDR_REQ_PERIOD_US   (1000 * 1000)
#define IDR_CIPHER_SIZE     128
#define IDR_VIDEO_CHANNEL   3   /* matches build_sd_response — video = ch 3 */

static int                s_idr_sock = -1;
static aa_tls_t          *s_idr_tls;
static pal_timer_t s_idr_timer;
static uint8_t            s_idr_cipher[IDR_CIPHER_SIZE];

static void idr_timer_cb(void *arg)
{
    (void)arg;
    if (s_idr_sock < 0 || !s_idr_tls) return;
    uint8_t vf[8];
    size_t  vp = 0;
    pb_w_uint32(vf, sizeof(vf), &vp, 1, 1 /* FOCUSED */);
    /* unrequested=false matches the initial post-setup VideoFocus we send
     * from handle_av_setup which did get phone to emit an IDR. With
     * unrequested=true the periodic timer was silently ignored. */
    pb_w_bool  (vf, sizeof(vf), &vp, 2, false);
    esp_err_t e = send_encrypted(s_idr_sock, s_idr_tls,
                                 (aa_channel_id_t)IDR_VIDEO_CHANNEL,
                                 AA_MSG_AV_VIDEO_FOCUS_IND,
                                 vf, vp, s_idr_cipher, IDR_CIPHER_SIZE);
    if (e != ESP_OK) {
        PAL_LOGW(TAG, "idr_request: send failed: %s", esp_err_to_name(e));
    }
}

static void idr_timer_start(int sock, aa_tls_t *tls)
{
    s_idr_sock = sock;
    s_idr_tls  = tls;
    if (!s_idr_timer) {
        s_idr_timer = pal_timer_create("aa_idr_req", idr_timer_cb, NULL);
        if (!s_idr_timer) {
            PAL_LOGW(TAG, "idr_request: timer create failed");
            return;
        }
    }
    pal_timer_start_periodic(s_idr_timer, IDR_REQ_PERIOD_US);
    PAL_LOGI(TAG, "idr_request: timer armed @ %u ms",
             (unsigned)(IDR_REQ_PERIOD_US / 1000));
}

static void idr_timer_stop(void)
{
    if (s_idr_timer) pal_timer_stop(s_idr_timer);
    s_idr_sock = -1;
    s_idr_tls  = NULL;
}

/* ---------- Main loop ---------- */

/* Send a PingRequest with current timestamp on the control channel. Used
 * as a liveness probe — if gearhead is still listening it should answer
 * with PingResponse echoing the timestamp. */
static esp_err_t send_ping(int sock, aa_tls_t *tls,
                           uint8_t *cipher_buf, size_t cipher_cap)
{
    uint64_t now_us = (uint64_t)pal_time_us();
    uint8_t body[16];
    size_t  bp = 0;
    pb_w_uint64(body, sizeof(body), &bp, 1, now_us);
    return send_encrypted(sock, tls, AA_CHANNEL_CONTROL, AA_MSG_PING_REQUEST,
                          body, bp, cipher_buf, cipher_cap);
}

esp_err_t aa_service_run(int sock, aa_tls_t *tls)
{
    uint8_t *cipher  = malloc(CIPHER_BUF_SIZE);
    uint8_t *plain   = malloc(PLAIN_BUF_SIZE);
    uint8_t *scratch = malloc(SCRATCH_SIZE);
    uint8_t *tx_cipher = malloc(TOUCH_CIPHER_SIZE);
    if (!cipher || !plain || !scratch || !tx_cipher) {
        free(cipher); free(plain); free(scratch); free(tx_cipher);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_OK;

    /* Drop any reassembly leftovers from a previous session — a TCP reconnect
     * shouldn't carry over half-finished video fragments. */
    recv_partial_reset();
    s_peer_shutdown_reason = -1;
    ensure_ssl_mutex();
    if (pal_mutex_lock(s_ssl_mutex)) {
        s_active_sock = sock;
        s_active_tls  = tls;
        pal_mutex_unlock(s_ssl_mutex);
    }

    touch_send_ctx_t touch_ctx = { .sock = sock, .tls = tls, .cipher = tx_cipher };
    if (touch_input_start(touch_send_event, &touch_ctx) != ESP_OK) {
        PAL_LOGW(TAG, "touch_input_start failed — input channel will be silent");
    }

    /* idr_timer_start(sock, tls);  -- VideoFocusIndication doesn't trigger
     * IDR on this phone (tested both unrequested=true and =false). Disabled
     * until we find a different forced-keyframe path. */

    while (true) {
        aa_channel_id_t ch;
        const uint8_t *msg;
        size_t plen;
        err = recv_decrypted(sock, tls, &ch, cipher, CIPHER_BUF_SIZE,
                             plain, PLAIN_BUF_SIZE, &msg, &plen);
        if (err != ESP_OK) {
            PAL_LOGW(TAG, "recv_decrypted: %s", esp_err_to_name(err));
            break;
        }
        if (plen < 2) {
            PAL_LOGW(TAG, "short message %u on ch %d", (unsigned)plen, ch);
            continue;
        }
        uint16_t msg_id = ((uint16_t)msg[0] << 8) | msg[1];
        const uint8_t *body = msg + 2;
        size_t body_len = plen - 2;
        /* Skip the rx log for the high-rate AV media flow and ping pings —
         * see noisy gate in send_encrypted for the same reason. */
        bool rx_noisy = (msg_id == AA_MSG_AV_MEDIA_DATA_TS) ||
                        (msg_id == AA_MSG_AV_MEDIA_DATA) ||
                        (ch == AA_CHANNEL_CONTROL && msg_id == AA_MSG_PING_REQUEST);
        if (!rx_noisy) {
            /* One line per inbound AA message — handshake debug only. */
            PAL_LOGD(TAG, "rx ch=%d msg=0x%04x len=%u",
                     ch, msg_id, (unsigned)body_len);
        }

        if (ch == AA_CHANNEL_CONTROL) {
            switch (msg_id) {
            case AA_MSG_SD_REQUEST:
                err = handle_sd_request(sock, tls, body, body_len,
                                        cipher, CIPHER_BUF_SIZE,
                                        scratch, SCRATCH_SIZE);
                break;
            case AA_MSG_PING_REQUEST:
                err = handle_ping(sock, tls, body, body_len,
                                  cipher, CIPHER_BUF_SIZE);
                break;
            case AA_MSG_AUDIO_FOCUS_REQ:
                err = handle_audio_focus(sock, tls, body, body_len,
                                         cipher, CIPHER_BUF_SIZE);
                break;
            case AA_MSG_NAV_FOCUS_REQ:
                err = handle_nav_focus(sock, tls, body, body_len,
                                       cipher, CIPHER_BUF_SIZE);
                break;
            case AA_MSG_SHUTDOWN_REQ:
                err = handle_shutdown_request(sock, tls, body, body_len,
                                              cipher, CIPHER_BUF_SIZE);
                if (err == ESP_OK) {
                    /* Response is out; leave the loop the way a peer close
                     * does (tcp_server maps this to "closed by the phone"). */
                    err = ESP_ERR_INVALID_STATE;
                    goto done;
                }
                break;
            default:
                PAL_LOGW(TAG, "control msg 0x%04x — not handled yet", msg_id);
                break;
            }
        } else if (msg_id == AA_MSG_CHANNEL_OPEN_REQ) {
            /* ChannelOpenRequest is sent on the channel being opened —
             * we reply on the same channel. */
            err = handle_channel_open(sock, tls, ch, body, body_len,
                                      cipher, CIPHER_BUF_SIZE);
        } else {
            /* Per-channel setup messages. The 0x80xx tag namespace overlaps
             * across channel kinds, so we dispatch on (kind, msg_id). */
            ch_kind_t kind = channel_kind(ch);
            bool handled = false;
            if (kind == CH_KIND_SENSOR && msg_id == AA_MSG_SENSOR_START_REQ) {
                err = handle_sensor_start(sock, tls, ch, body, body_len,
                                          cipher, CIPHER_BUF_SIZE);
                handled = true;
            } else if (kind == CH_KIND_TOUCH && msg_id == AA_MSG_INPUT_BINDING_REQ) {
                err = handle_input_binding(sock, tls, ch, body, body_len,
                                           cipher, CIPHER_BUF_SIZE);
                handled = true;
            } else if (kind == CH_KIND_MIC && msg_id == AA_MSG_AV_MEDIA_SETUP_REQ) {
                /* Same MediaSetupResponse as the AV channels (status OK,
                 * max_unacked=1, configs=[0]); the focus pushes inside
                 * handle_av_setup are keyed on video / ch 4 and stay quiet. */
                err = handle_av_setup(sock, tls, ch, body, body_len,
                                      cipher, CIPHER_BUF_SIZE);
                handled = true;
            } else if (kind == CH_KIND_MIC && msg_id == AA_MSG_AV_INPUT_OPEN_REQ) {
                err = handle_av_input_open(sock, tls, ch, body, body_len,
                                           cipher, CIPHER_BUF_SIZE);
                handled = true;
            } else if (kind == CH_KIND_MIC && msg_id == AA_MSG_AV_MEDIA_ACK) {
                /* Phone acking our PCM chunks — see mic_pcm_cb. */
                __atomic_fetch_add(&s_mic_ctx.acked, 1, __ATOMIC_RELAXED);
                handled = true;
            } else if ((kind == CH_KIND_AV_VIDEO || kind == CH_KIND_AV_AUDIO) &&
                       msg_id == AA_MSG_AV_MEDIA_SETUP_REQ) {
                err = handle_av_setup(sock, tls, ch, body, body_len,
                                      cipher, CIPHER_BUF_SIZE);
                handled = true;
            } else if ((kind == CH_KIND_AV_VIDEO || kind == CH_KIND_AV_AUDIO) &&
                       msg_id == AA_MSG_AV_MEDIA_START_REQ) {
                handle_av_start(ch, body, body_len);
                handled = true;
            } else if ((kind == CH_KIND_AV_VIDEO || kind == CH_KIND_AV_AUDIO) &&
                       (msg_id == AA_MSG_AV_MEDIA_DATA_TS ||
                        msg_id == AA_MSG_AV_MEDIA_DATA)) {
                /* Video: enqueue and let the decoder task fire the ack
                 * after display. That makes gearhead's max_unacked window
                 * pace the phone to our actual decode rate (~22 fps) — if
                 * we ack on receive instead the phone free-runs at 22 fps,
                 * the queue back-pressures push, and the recv-loop stall
                 * trips FRAMER_WRITER_STALL on the phone within 20-30 s.
                 *
                 * Audio: still ack synchronously here. We don't have an
                 * audio sink yet, but the phone needs the ack to keep the
                 * stream open.
                 *
                 * AVMediaWithTimestampIndication has an 8-byte big-endian
                 * timestamp prefix before the H.264 NAL payload — skip it.
                 * AVMediaIndication (no timestamp) is typically SPS/PPS. */
                if (kind == CH_KIND_AV_VIDEO) {
                    video_stats_tick(body_len);
                    const uint8_t *nal = body;
                    size_t         nal_len = body_len;
                    if (msg_id == AA_MSG_AV_MEDIA_DATA_TS && body_len >= 8) {
                        nal     = body + 8;
                        nal_len = body_len - 8;
                    }
                    s_av_ack_ctx.sock = sock;
                    s_av_ack_ctx.tls  = tls;
                    s_av_ack_ctx.ch   = ch;
                    h264_pipe_push(nal, nal_len, av_ack_callback, &s_av_ack_ctx);
                } else {
                    err = send_av_media_ack(sock, tls, ch, cipher, CIPHER_BUF_SIZE);
                }
                handled = true;
            }
            if (!handled) {
                PAL_LOGW(TAG, "ch %d msg 0x%04x — not handled yet", ch, msg_id);
                PAL_LOG_HEXDUMP(TAG, body, body_len > 32 ? 32 : body_len);
            }
        }

        if (err != ESP_OK) {
            PAL_LOGE(TAG, "handler failed: %s", esp_err_to_name(err));
            break;
        }
    }
done:

    idr_timer_stop();
    touch_input_stop();
    /* Joins the capture task before the TLS context goes away; the ctx
     * pointer is cleared under s_ssl_mutex below like the AV ack one. */
    mic_capture_stop();
    /* Detach the deferred AV acks from this session's TLS context before the
     * caller frees it — see av_ack_callback. */
    ensure_ssl_mutex();
    if (pal_mutex_lock(s_ssl_mutex)) {
        s_active_sock     = -1;
        s_active_tls      = NULL;
        s_av_ack_ctx.tls  = NULL;
        s_av_ack_ctx.sock = -1;
        s_mic_ctx.open    = false;
        s_mic_ctx.tls     = NULL;
        pal_mutex_unlock(s_ssl_mutex);
    }
    recv_partial_reset();
    free(cipher); free(plain); free(scratch); free(tx_cipher);
    return err;
}
