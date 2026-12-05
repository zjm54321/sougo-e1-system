/* Measure the actual engine pipeline without hiding its startup lookahead.
 * Uses the production source verbatim; only WAV startup/tail bookkeeping differs. */
#define main production_main
#include "sogou_audio_dsp.c"
#undef main

int main(int argc, char **argv)
{
    Options o;
    if (options(argc, argv, &o) || !o.in || !o.out || o.rate != 48000) return 2;
    Reader reader = {0};
    Writer output = {0};
    DSP *d = calloc(1, sizeof *d);
    int result = 1;
    if (!d || dsp_init(d, &o) || reader_open(&reader, o.in, o.rate) ||
        writer_open(&output, o.out, o.rate, o.channels)) goto done;
    float input[MAX_FRAME][8], signal[2][MAX_FRAME], processed[MAX_FRAME*2];
    int count;
    result = 0;
    while ((count = reader_read(&reader, input, 480)) > 0) {
        mix_frame(d, &o, input, (unsigned)count, signal);
        finish_frame(d, &o, signal, (unsigned)count, 480, processed);
        if (writer_write(&output, processed, 480)) { result = 1; break; }
    }
    if (count < 0) result = 1;
    for (unsigned i = 0; !result && i < NR_DELAY_FRAMES; ++i) {
        memset(signal, 0, sizeof signal);
        finish_frame(d, &o, signal, 0, 480, processed);
        if (writer_write(&output, processed, 480)) result = 1;
    }
done:
    if (reader.f) fclose(reader.f);
    if (writer_close(&output)) result = 1;
    if (d) {
        for (unsigned c = 0; c < 2; ++c) if (d->rn[c]) rnnoise_destroy(d->rn[c]);
        free(d);
    }
    return result;
}
