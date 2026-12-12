/* Link stubs. Video decode (Mesa vl) is not built for iOS: report unsupported. */
long vl_video_buffer_create(void) { return 0; }
long vl_video_buffer_destroy(void) { return 0; }
long vl_video_buffer_get_associated_data(void) { return 0; }
long vl_video_buffer_is_format_supported(void) { return 0; }
long vl_video_buffer_set_associated_data(void) { return 0; }
/* TODO: these two are called by sweetgl.c but their sources are not in the repo. */
void sweetgl_layerdump_start(void) {}
void sweetgl_vibrant_fill_install(void) {}
