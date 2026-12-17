/*
 * Skips through a Dahua .dav export with libavformat the way mpv's demuxer
 * does (demux_lavf.c: av_seek_frame on stream -1 in AV_TIME_BASE units,
 * AVSEEK_FLAG_BACKWARD, again without it if that fails), and checks that
 * after each skip every stream's first packet is at the time skipped to.
 *
 *   dhav_seek FILE.dav
 *
 * Prints one line per skip; exits 0 when every skip lands, 1 when one lands
 * off (FFmpeg's dhav reader without packaging/ffmpeg-patches/0001: a skip
 * ahead past what was read lands 65.5 s late), 2 on an error.
 * Built and run by check.sh, against the FFmpeg the Mac's libmpv is built on.
 */
#include <libavformat/avformat.h>
#include <stdio.h>

#define TOLERANCE 2.0 /* s: a skip lands on the I-frame (one a second) at or before it */

static double secs(const AVStream *st, int64_t ts, double start)
{
    return ts * av_q2d(st->time_base) - start;
}

/* Reads packets until one of the default stream reaches `until` seconds. */
static int play_to(AVFormatContext *s, AVPacket *pkt, double until, double start)
{
    int vi = av_find_default_stream_index(s);
    for (;;) {
        int r = av_read_frame(s, pkt);
        if (r < 0)
            return r;
        int done = pkt->stream_index == vi && pkt->pts != AV_NOPTS_VALUE &&
                   secs(s->streams[vi], pkt->pts, start) >= until;
        av_packet_unref(pkt);
        if (done)
            return 0;
    }
}

/* Skips to `to` seconds as mpv does; 1 if every stream's first packet after
 * it lands within TOLERANCE, 0 if not, -1 on an error. */
static int skip(AVFormatContext *s, AVPacket *pkt, double from, double to, double start)
{
    int64_t ts = (int64_t)((start + to) * AV_TIME_BASE);
    int r = av_seek_frame(s, -1, ts, AVSEEK_FLAG_BACKWARD);
    if (r < 0)
        r = av_seek_frame(s, -1, ts, 0);
    if (r < 0) {
        printf("skip %5.1f -> %5.1f s: the seek failed (%s)\n", from, to, av_err2str(r));
        return -1;
    }
    double first[8];
    int seen = 0, ok = 1;
    for (unsigned i = 0; i < s->nb_streams && i < 8; i++)
        first[i] = -1e9;
    while (seen < (int)s->nb_streams && seen < 8) {
        if ((r = av_read_frame(s, pkt)) < 0) {
            printf("skip %5.1f -> %5.1f s: no packet after it (%s)\n", from, to, av_err2str(r));
            return -1;
        }
        unsigned i = pkt->stream_index;
        if (i < 8 && first[i] == -1e9 && pkt->pts != AV_NOPTS_VALUE) {
            first[i] = secs(s->streams[i], pkt->pts, start);
            seen++;
        }
        av_packet_unref(pkt);
    }
    printf("skip %5.1f -> %5.1f s:", from, to);
    for (unsigned i = 0; i < s->nb_streams && i < 8; i++) {
        const char *kind = av_get_media_type_string(s->streams[i]->codecpar->codec_type);
        int good = first[i] > to - TOLERANCE && first[i] < to + TOLERANCE;
        printf("  %s at %.3f%s", kind ? kind : "?", first[i], good ? "" : " (OFF)");
        ok &= good;
    }
    printf("  %s\n", ok ? "lands" : "LANDS OFF");
    return ok;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s FILE.dav\n", argv[0]);
        return 2;
    }
    av_log_set_level(AV_LOG_ERROR);
    AVFormatContext *s = NULL;
    int r = avformat_open_input(&s, argv[1], NULL, NULL);
    if (r < 0 || (r = avformat_find_stream_info(s, NULL)) < 0) {
        fprintf(stderr, "can't open %s: %s\n", argv[1], av_err2str(r));
        return 2;
    }
    if (strcmp(s->iformat->name, "dhav") || s->nb_streams != 2 || s->start_time == AV_NOPTS_VALUE) {
        fprintf(stderr, "%s: not read as a .dav film with sound (%s, %u streams)\n",
                argv[1], s->iformat->name, s->nb_streams);
        return 2;
    }
    double start = s->start_time / (double)AV_TIME_BASE;
    printf("%s: %s, %.1f s, FFmpeg %s\n", argv[1], s->iformat->name,
           s->duration / (double)AV_TIME_BASE, av_version_info());

    /* Played, then skipped: each skip ahead under a minute. Targets between
     * I-frames, as a person's skips are: one on an I-frame's own time is
     * taken by dhav_read_seek itself, which starts the times anew. */
    static const struct { double play_to, skip_to; } steps[] = {
        { 5, 25.4 },   /* +20 s, past what was read */
        { 26, 70.6 },  /* +44 s, past what was read */
        { 71, 40.3 },  /* back 31 s, into what was read */
        { 41, 50.5 },  /* +9 s, into what was read */
        { 51, 80.7 },  /* +29 s, past what was read */
        { 82, 90.2 },  /* +8 s, past what was read */
    };
    AVPacket *pkt = av_packet_alloc();
    int all = 1;
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        if (play_to(s, pkt, steps[i].play_to, start) < 0) {
            printf("the file ended before %.1f s\n", steps[i].play_to);
            return 2;
        }
        int got = skip(s, pkt, steps[i].play_to, steps[i].skip_to, start);
        if (got < 0)
            return 2;
        all &= got;
    }
    av_packet_free(&pkt);
    avformat_close_input(&s);
    printf(all ? "every skip lands\n" : "a skip lands off\n");
    return all ? 0 : 1;
}
