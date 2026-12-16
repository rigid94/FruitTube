// ffstub.c - FFmpeg 7.1 built with only the H.264 decoder leaves aom_film_grain.o out of libavcodec, yet its H.264
// code calls this when a decoder is reset. Nothing ever fills what it would free (that takes the AV1 film grain
// reader, which is not compiled in), so there is nothing to do.
void ff_aom_uninit_film_grain_params(void *s);
void ff_aom_uninit_film_grain_params(void *s) { (void)s; }
