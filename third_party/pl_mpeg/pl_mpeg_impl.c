// pl_mpeg_impl.c: the pl_mpeg implementation, compiled once (engine/video.cpp uses the header)
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define PL_MPEG_IMPLEMENTATION
#include "pl_mpeg.h"

// (Kosmos) plm_seek() goes through the video stream; a reader with only its sound enabled seeks with this instead:
// to the audio packet at or before `time`. Returns 1 on success.
int plm_seek_audio(plm_t *self, double time) {
	if (!plm_init_decoders(self) || !self->audio_packet_type) {
		return 0;
	}
	int type = self->audio_packet_type;
	double start_time = plm_demux_get_start_time(self->demux, type);
	double duration = plm_demux_get_duration(self->demux, type);
	if (time < 0) {
		time = 0;
	}
	else if (time > duration) {
		time = duration;
	}
	plm_packet_t *packet = plm_demux_seek(self->demux, time, type, 0);
	if (!packet) {
		return 0;
	}
	plm_audio_rewind(self->audio_decoder);
	plm_audio_set_time(self->audio_decoder, packet->pts - start_time);
	plm_buffer_write(self->audio_buffer, packet->data, packet->length);
	self->time = packet->pts - start_time;
	self->has_ended = 0;
	return 1;
}
