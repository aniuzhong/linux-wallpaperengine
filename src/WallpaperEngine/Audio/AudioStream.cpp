#include "AudioStream.h"
#include "WallpaperEngine/Logging/Log.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <iostream>

// maximum size of the queue to prevent reading too much data

using namespace WallpaperEngine::Audio;

namespace {
struct SDLMutexGuard {
    explicit SDLMutexGuard (SDL_mutex* mutex) : m_mutex (mutex) { SDL_LockMutex (this->m_mutex); }
    ~SDLMutexGuard () { SDL_UnlockMutex (this->m_mutex); }
    SDLMutexGuard (const SDLMutexGuard&) = delete;
    SDLMutexGuard& operator= (const SDLMutexGuard&) = delete;

private:
    SDL_mutex* m_mutex;
};
} // namespace

int audio_read_thread (void* arg) {
    SDL_mutex* waitMutex = SDL_CreateMutex ();
    auto* stream = static_cast<AudioStream*> (arg);
    AVPacket* packet = av_packet_alloc ();
    int ret = 0;

    if (waitMutex == nullptr) {
	sLog.exception ("Cannot create mutex for audio playback waiting");
    }

    while (ret >= 0 && stream->getAudioContext ().getApplicationContext ().state.general.keepRunning
	   && stream->isInitialized ()) {
	// give the cpu some time to play the queued frames if there's enough info there
	if (stream->getQueueSize () >= MAX_QUEUE_SIZE
	    || (stream->getQueuePacketCount () > MIN_FRAMES
		&& (av_q2d (stream->getTimeBase ()) * stream->getQueueDuration () > 1.0))) {
	    SDL_LockMutex (waitMutex);
	    SDL_CondWaitTimeout (stream->getWaitCondition (), waitMutex, 10);
	    SDL_UnlockMutex (waitMutex);
	    continue;
	}

	ret = av_read_frame (stream->getFormatContext (), packet);

	if (ret == AVERROR_EOF) {
	    if (!stream->isRepeat ()) {
		stream->markFinished ();
		continue;
	    }

	    // seek to the beginning of the file again for looping playback
	    avformat_seek_file (stream->getFormatContext (), stream->getAudioStream (), 0, 0, 0, ~AVSEEK_FLAG_FRAME);
	    stream->flushDecoder ();
	    ret = 0;
	    continue;
	}

	// TODO: PROPERLY IMPLEMENT THIS
	if (packet->stream_index == stream->getAudioStream ()) {
	    stream->queuePacket (packet);
	} else {
	    av_packet_unref (packet);
	}
    }

    // A failed read also leaves a non-repeating stream without data; mark it
    // finished so a later play() can retry instead of being treated as active.
    if (!stream->isRepeat ()) {
	stream->markFinished ();
    }

    // stop the audio too just in case
    SDL_DestroyMutex (waitMutex);

    return 0;
}

static bool audio_stream_stopped (const AudioStream* stream) {
    return stream->isStopped () || !stream->getAudioContext ().getApplicationContext ().state.general.keepRunning;
}

static int audio_read_data_callback (void* streamarg, uint8_t* buffer, int buffer_size) {
    const auto stream = static_cast<AudioStream*> (streamarg);

    // A blocked av_read_frame() must be interruptible when the wallpaper stops;
    // otherwise SDL_WaitThread in ~AudioStream waits forever.
    if (audio_stream_stopped (stream)) {
	return AVERROR_EXIT;
    }

    // check if we're at eof and return the right value
    if (stream->getBuffer ()->eof ()) {
	return AVERROR_EOF;
    }

    stream->getBuffer ()->read (reinterpret_cast<std::istream::char_type*> (buffer), buffer_size);

    if (stream->getBuffer ()->fail () && !stream->getBuffer ()->eof ()) {
	return AVERROR_INVALIDDATA;
    }

    // Returning 0 is invalid for an FFmpeg read callback and was logged as
    // "Invalid return value 0 for stream protocol". Treat it as EOF.
    const auto read = stream->getBuffer ()->gcount ();
    return read > 0 ? static_cast<int> (read) : AVERROR_EOF;
}

int64_t audio_seek_data_callback (void* streamarg, int64_t offset, int whence) {
    const auto stream = static_cast<AudioStream*> (streamarg);

    if (audio_stream_stopped (stream)) {
	return AVERROR_EXIT;
    }

    // reset error state
    stream->getBuffer ()->clear ();

    if (whence & AVSEEK_SIZE) {
	const auto current = stream->getBuffer ()->tellg ();
	stream->getBuffer ()->seekg (0, std::ios_base::end);
	const auto end = stream->getBuffer ()->tellg ();
	stream->getBuffer ()->seekg (current, std::ios_base::beg);
	return end;
    }

    switch (whence) {
	case SEEK_CUR:
	    stream->getBuffer ()->seekg (offset, std::ios_base::cur);
	    break;
	case SEEK_SET:
	    stream->getBuffer ()->seekg (offset, std::ios_base::beg);
	    break;
	case SEEK_END:
	    stream->getBuffer ()->seekg (offset, std::ios_base::end);
	    break;
    }

    const auto position = stream->getBuffer ()->tellg ();
    return position >= 0 ? static_cast<int64_t> (position) : AVERROR (EIO);
}

AudioStream::AudioStream (AudioContext& context, const std::string& filename, const bool repeat) :
    m_audioContext (context), m_repeat (repeat) {
    this->loadCustomContent (filename.c_str ());
}

AudioStream::AudioStream (AudioContext& context, const ReadStreamSharedPtr& buffer, const bool repeat) :
    m_audioContext (context), m_repeat (repeat) {
    // setup a custom context first
    this->m_formatContext = avformat_alloc_context ();

    if (this->m_formatContext == nullptr) {
	sLog.exception ("Cannot allocate ffmpeg format context");
    }

    this->m_buffer = buffer;

    // setup custom io for it
    this->m_formatContext->pb = avio_alloc_context (
	static_cast<uint8_t*> (av_malloc (4096)), 4096, 0, this, &audio_read_data_callback, nullptr,
	&audio_seek_data_callback
    );

    if (this->m_formatContext->pb == nullptr) {
	sLog.exception ("Cannot create avio context");
    }

    // continue the normal load procedure
    this->loadCustomContent ();
}

AudioStream::AudioStream (AudioContext& audioContext, AVCodecContext* context) :
    m_audioContext (audioContext), m_context (context), m_queue (new PacketQueue) {
    this->initialize ();
}

AudioStream::~AudioStream () {
    // stop the audio
    this->stop ();

    if (this->m_audioThread != nullptr) {
	// wait for the thread to finish
	SDL_WaitThread (this->m_audioThread, nullptr);
    }

    this->m_audioThread = nullptr;

    // No queue wait here: SDLAudioDriver::removeStream() has already waited for
    // the audio callback to leave this stream, and the reader thread is gone.
    // Waiting on the "buffer consumed" condition used to block up to 100 ms per
    // destroyed stream whenever the callback no longer signalled it, which was
    // audible as a hitch every time a one-shot sound was stopped.

    // Drop packets that were queued but never decoded (automute, early stop or
    // a one-shot that was replaced before the callback drained it).
    while (this->m_queue != nullptr && this->dequeuePacket ()) {
	av_packet_unref (this->m_decodePacket);
    }

    if (this->m_swrctx != nullptr && swr_is_initialized (this->m_swrctx) == true) {
	swr_close (this->m_swrctx);
    }
    if (this->m_swrctx != nullptr) {
	swr_free (&this->m_swrctx);
    }
    if (this->m_decodePacket != nullptr) {
	av_packet_free (&this->m_decodePacket);
    }
    if (this->m_decodeFrame != nullptr) {
	av_frame_free (&this->m_decodeFrame);
    }
    if (this->m_queue != nullptr && this->m_queue->packetList != nullptr) {
#if FF_API_FIFO_OLD_API
	av_fifo_free (this->m_queue->packetList);
	this->m_queue->packetList = nullptr;
#else
	av_fifo_freep2 (&this->m_queue->packetList);
#endif /* FF_API_FIFO_OLD_API */
    }

    if (this->m_queue != nullptr) {
	if (this->m_queue->mutex != nullptr) {
	    SDL_DestroyMutex (this->m_queue->mutex);
	}
	if (this->m_queue->wait != nullptr) {
	    SDL_DestroyCond (this->m_queue->wait);
	}
    }

    if (this->m_decoderMutex != nullptr) {
	SDL_DestroyMutex (this->m_decoderMutex);
	this->m_decoderMutex = nullptr;
    }

    delete this->m_queue;

    if (this->m_formatContext != nullptr) {
	avformat_free_context (this->m_formatContext);
    }

    if (this->m_context != nullptr) {
	avcodec_free_context (&this->m_context);
    }
}

void AudioStream::loadCustomContent (const char* filename) {
    if (avformat_open_input (&this->m_formatContext, filename, nullptr, nullptr) != 0) {
	sLog.exception ("Cannot open audio file: ", filename);
    }
    if (avformat_find_stream_info (this->m_formatContext, nullptr) < 0) {
	sLog.exception ("Cannot determine file format: ", filename);
    }

    // find the audio stream
    for (unsigned int i = 0; i < this->m_formatContext->nb_streams; i++) {
	if (this->m_formatContext->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO
	    && this->m_audioStream == NO_AUDIO_STREAM) {
	    this->m_audioStream = i;
	}
    }

    if (this->m_audioStream == NO_AUDIO_STREAM) {
	sLog.exception ("Cannot find an audio stream in file ", filename);
    }

    // get the decoder for it and alloc the required context
    const AVCodec* aCodec
	= avcodec_find_decoder (this->m_formatContext->streams[this->m_audioStream]->codecpar->codec_id);

    if (aCodec == nullptr) {
	sLog.exception ("Cannot initialize audio decoder for file: ", filename);
    }

    // alocate context
    AVCodecContext* avCodecContext = avcodec_alloc_context3 (aCodec);

    if (avcodec_parameters_to_context (avCodecContext, this->m_formatContext->streams[this->m_audioStream]->codecpar)
	!= 0) {
	sLog.exception ("Cannot initialize audio decoder parameters");
    }

    // finally open
    avcodec_open2 (avCodecContext, aCodec, nullptr);

    // initialize default data
    this->m_context = avCodecContext;
    this->m_queue = new PacketQueue;

    this->initialize ();

    // initialize an SDL thread to read the file
    this->m_audioThread = SDL_CreateThread (audio_read_thread, filename, this);
}

void AudioStream::initialize () {
// allocate the FIFO buffer
#if FF_API_FIFO_OLD_API
    this->m_queue->packetList = av_fifo_alloc (sizeof (MyAVPacketList));
#else
    this->m_queue->packetList = av_fifo_alloc2 (1, sizeof (MyAVPacketList), AV_FIFO_FLAG_AUTO_GROW);
#endif

#if FF_API_OLD_CHANNEL_LAYOUT
    int64_t out_channel_layout;

    // set output audio channels based on the input audio channels
    switch (this->m_audioContext.getChannels ()) {
	case 1:
	    out_channel_layout = AV_CH_LAYOUT_MONO;
	    break;
	case 2:
	    out_channel_layout = AV_CH_LAYOUT_STEREO;
	    break;
	default:
	    out_channel_layout = AV_CH_LAYOUT_SURROUND;
	    break;
    }

    // some files (e.g. wavs exported without a channel mask) carry no channel layout,
    // infer one from the channel count or swr will refuse to initialize
    int64_t in_channel_layout = this->getContext ()->channel_layout;

    if (in_channel_layout == 0
	|| av_get_channel_layout_nb_channels (in_channel_layout) != this->getContext ()->channels) {
	in_channel_layout = av_get_default_channel_layout (this->getContext ()->channels);
    }

    // initialize swrctx
    this->m_swrctx = swr_alloc_set_opts (
	nullptr, out_channel_layout, this->m_audioContext.getFormat (), this->m_audioContext.getSampleRate (),
	in_channel_layout, this->getContext ()->sample_fmt, this->getContext ()->sample_rate, 0, nullptr
    );
#else
    AVChannelLayout out_channel_layout;
    int64_t out_channel_mask;

    // set output audio channels based on the input audio channels
    switch (this->m_audioContext.getChannels ()) {
	case 1:
	    out_channel_mask = AV_CH_LAYOUT_MONO;
	    break;
	case 2:
	    out_channel_mask = AV_CH_LAYOUT_STEREO;
	    break;
	default:
	    out_channel_mask = AV_CH_LAYOUT_SURROUND;
	    break;
    }

    if (av_channel_layout_from_mask (&out_channel_layout, out_channel_mask) != 0) {
	sLog.exception ("Cannot get channel layout from mask");
    }

    // some files (e.g. wavs exported without a channel mask) carry no channel layout,
    // infer one from the channel count or swr will refuse to initialize
    AVChannelLayout in_channel_layout;

    if (av_channel_layout_copy (&in_channel_layout, &this->m_context->ch_layout) != 0) {
	sLog.exception ("Cannot copy input channel layout");
    }

    if (in_channel_layout.order == AV_CHANNEL_ORDER_UNSPEC) {
	av_channel_layout_default (&in_channel_layout, in_channel_layout.nb_channels);
    }

    swr_alloc_set_opts2 (
	&this->m_swrctx, &out_channel_layout, this->m_audioContext.getFormat (), this->m_audioContext.getSampleRate (),
	&in_channel_layout, this->m_context->sample_fmt, this->m_context->sample_rate, 0, nullptr
    );

    av_channel_layout_uninit (&in_channel_layout);
#endif

    if (this->m_swrctx == nullptr) {
	sLog.exception ("Cannot initialize swrctx for audio resampling");
    }

    // initialize the context
    if (swr_init (this->m_swrctx) < 0) {
	sLog.exception ("Failed to initialize the resampling context.");
    }

    // setup the queue information
    this->m_queue->mutex = SDL_CreateMutex ();
    this->m_queue->wait = SDL_CreateCond ();
    this->m_decoderMutex = SDL_CreateMutex ();

    if (this->m_decoderMutex == nullptr) {
	sLog.exception ("Cannot create decoder mutex for audio stream");
    }

    this->m_decodeFrame = av_frame_alloc ();
    this->m_decodePacket = av_packet_alloc ();

    if (!this->m_decodeFrame) {
	sLog.exception ("Could not allocate AVFrame.\n");
    }
    if (!this->m_decodePacket) {
	sLog.exception ("Could not allocate AVPacket.\n");
    }

    this->m_initialized = true;
    this->m_stopped = false;
    this->m_finished = false;
}

bool AudioStream::isStopped () const { return m_stopped.load (); }

bool AudioStream::isFinished () const { return m_finished.load (); }

void AudioStream::markFinished () { this->m_finished = true; }

void AudioStream::queuePacket (AVPacket* pkt) {
    // clone the packet
    AVPacket* clone = av_packet_alloc ();

    if (clone == nullptr) {
	return;
    }

    av_packet_move_ref (clone, pkt);

    SDL_LockMutex (this->m_queue->mutex);
    const bool gotQueued = this->doQueue (clone);
    SDL_UnlockMutex (this->m_queue->mutex);

    if (!gotQueued) {
	av_packet_free (&clone);
    }
}

bool AudioStream::doQueue (AVPacket* pkt) {
    MyAVPacketList entry { pkt };

#if FF_API_FIFO_OLD_API
    if (av_fifo_space (this->m_queue->packetList) < static_cast<int> (sizeof (entry))) {
	if (av_fifo_grow (this->m_queue->packetList, sizeof (entry)) < 0) {
	    return false;
	}
    }

    av_fifo_generic_write (this->m_queue->packetList, &entry, sizeof (entry), nullptr);
#else
    // write the entry if possible
    if (av_fifo_write (this->m_queue->packetList, &entry, 1) < 0) {
	return false;
    }
#endif

    this->m_queue->nb_packets++;
    this->m_queue->size += std::max (entry.packet->size, 0) + sizeof (entry);
    this->m_queue->duration += entry.packet->duration;

    return true;
}

bool AudioStream::dequeuePacket () {
    MyAVPacketList entry {};
    bool gotPacket = false;

    SDL_LockMutex (this->m_queue->mutex);

    // Always try the queue first. When the reader reached EOF it marks the
    // stream finished, but the packets it queued before EOF still have to be
    // decoded: checking m_finished before reading would leave them stuck in
    // the FIFO forever and make decodeFrame spin on an "empty" stream.
    for (;;) {
#if FF_API_FIFO_OLD_API
	int ret = -1;

	if (av_fifo_size (this->m_queue->packetList) >= static_cast<int> (sizeof (entry))) {
	    ret = av_fifo_generic_read (this->m_queue->packetList, &entry, sizeof (entry), nullptr);
	}
#else
	const int ret = av_fifo_read (this->m_queue->packetList, &entry, 1);
#endif

	// enough data available, read it
	if (ret >= 0) {
	    this->m_queue->nb_packets--;
	    this->m_queue->size -= std::max (entry.packet->size, 0) + sizeof (entry);
	    this->m_queue->duration -= entry.packet->duration;

	    if (entry.packet->size <= 0) {
		// malformed entry: dropping it keeps the decode loop bounded
		// instead of feeding the decoder an impossible packet forever
		av_packet_free (&entry.packet);
		continue;
	    }

	    // move the reference and free the old one
	    av_packet_move_ref (this->m_decodePacket, entry.packet);
	    av_packet_free (&entry.packet);
	    gotPacket = true;
	    break;
	}

	// Nothing queued right now. Never sleep here: the audio callback runs
	// with the driver's stream-list mutex held, so a wait would stall the
	// render thread in removeStream().
	break;
    }

    SDL_UnlockMutex (this->m_queue->mutex);

    return gotPacket;
}

AVCodecContext* AudioStream::getContext () const { return this->m_context; }

AVFormatContext* AudioStream::getFormatContext () const { return this->m_formatContext; }

int AudioStream::getAudioStream () const { return this->m_audioStream; }

bool AudioStream::isInitialized () const { return this->m_initialized.load (); }

void AudioStream::setRepeat (const bool newRepeat) { this->m_repeat = newRepeat; }

bool AudioStream::isRepeat () const { return this->m_repeat.load (); }

void AudioStream::flushDecoder () {
    if (this->m_decoderMutex == nullptr || this->m_context == nullptr) {
	return;
    }

    SDL_LockMutex (this->m_decoderMutex);

    // Discard frames buffered for the old playback position and drop a packet
    // that was dequeued but not accepted by the decoder yet. Otherwise the
    // next callback would feed pre-seek data into the flushed decoder.
    avcodec_flush_buffers (this->m_context);

    if (this->m_decodePacket != nullptr) {
	av_packet_unref (this->m_decodePacket);
    }

    SDL_UnlockMutex (this->m_decoderMutex);
}

ReadStreamSharedPtr& AudioStream::getBuffer () { return this->m_buffer; }

SDL_cond* AudioStream::getWaitCondition () const { return this->m_queue->wait; }

size_t AudioStream::getQueueSize () const { return this->m_queue->size; }

int AudioStream::getQueuePacketCount () const { return this->m_queue->nb_packets.load (); }

AVRational AudioStream::getTimeBase () const {
    if (this->m_audioStream == NO_AUDIO_STREAM) {
	return { 0, 0 };
    }

    return this->m_formatContext->streams[this->m_audioStream]->time_base;
}

int64_t AudioStream::getQueueDuration () const { return this->m_queue->duration; }

bool AudioStream::isQueueEmpty () const { return this->m_queue->nb_packets.load () == 0; }

SDL_mutex* AudioStream::getMutex () const { return this->m_queue->mutex; }

void AudioStream::stop () {
    if (!this->isInitialized ()) {
	return;
    }

    // stop the threads running
    this->m_stopped = true;
    this->m_initialized = false;
    this->m_finished = true;

    // wake up any thread still waiting on the queue (the audio callback drains
    // it under this mutex, and the reader thread may be sleeping on it too)
    if (this->m_queue != nullptr) {
	SDL_LockMutex (this->m_queue->mutex);
	SDL_CondBroadcast (this->m_queue->wait);
	SDL_UnlockMutex (this->m_queue->mutex);
    }
}

int AudioStream::resampleAudio (uint8_t* out_buf, const int out_size) {
    int out_linesize = 0;
    int ret;
    int out_nb_channels;
    int out_nb_samples;
    uint8_t** resampled_data = nullptr;
    int resampled_data_size;

    // retrieve number of audio samples (per channel)
    const int in_nb_samples = this->m_decodeFrame->nb_samples;
    if (in_nb_samples <= 0) {
	sLog.error ("in_nb_samples error.");
	return -1;
    }

    int max_out_nb_samples = out_nb_samples = av_rescale_rnd (
	in_nb_samples, this->m_audioContext.getSampleRate (), this->getContext ()->sample_rate, AV_ROUND_UP
    );

    // check rescaling was successful
    if (max_out_nb_samples <= 0) {
	sLog.error ("av_rescale_rnd error.");
	return -1;
    }

    // get number of output audio channels
#if FF_API_OLD_CHANNEL_LAYOUT
    int64_t out_channel_layout;

    // set output audio channels based on the input audio channels
    switch (this->m_audioContext.getChannels ()) {
	case 1:
	    out_channel_layout = AV_CH_LAYOUT_MONO;
	    break;
	case 2:
	    out_channel_layout = AV_CH_LAYOUT_STEREO;
	    break;
	default:
	    out_channel_layout = AV_CH_LAYOUT_SURROUND;
	    break;
    }

    out_nb_channels = av_get_channel_layout_nb_channels (out_channel_layout);
#else
    int64_t out_channel_mask;

    // set output audio channels based on the input audio channels
    switch (this->m_audioContext.getChannels ()) {
	case 1:
	    out_channel_mask = AV_CH_LAYOUT_MONO;
	    break;
	case 2:
	    out_channel_mask = AV_CH_LAYOUT_STEREO;
	    break;
	default:
	    out_channel_mask = AV_CH_LAYOUT_SURROUND;
	    break;
    }

    AVChannelLayout out_channel_layout;
    if (av_channel_layout_from_mask (&out_channel_layout, out_channel_mask) != 0) {
	sLog.exception ("Cannot get channel layout from mask");
    }

    out_nb_channels = out_channel_layout.nb_channels;
    av_channel_layout_uninit (&out_channel_layout);
#endif
    ret = av_samples_alloc_array_and_samples (
	&resampled_data, &out_linesize, out_nb_channels, out_nb_samples, this->m_audioContext.getFormat (), 0
    );

    if (ret < 0) {
	sLog.error ("av_samples_alloc_array_and_samples() error: Could not allocate destination samples.");
	return -1;
    }

    // retrieve output samples number taking into account the progressive delay
    out_nb_samples = av_rescale_rnd (
	swr_get_delay (this->m_swrctx, this->getContext ()->sample_rate) + in_nb_samples,
	this->m_audioContext.getSampleRate (), this->getContext ()->sample_rate, AV_ROUND_UP
    );

    // check output samples number was correctly retrieved
    if (out_nb_samples <= 0) {
	sLog.error ("av_rescale_rnd error");
	return -1;
    }

    if (out_nb_samples > max_out_nb_samples) {
	// free memory block and set pointer to NULL
	av_freep (&resampled_data[0]);

	// Allocate a samples buffer for out_nb_samples samples
	ret = av_samples_alloc (
	    resampled_data, &out_linesize, out_nb_channels, out_nb_samples, this->m_audioContext.getFormat (), 1
	);

	// check samples buffer correctly allocated
	if (ret < 0) {
	    sLog.error ("av_samples_alloc failed.");
	    return -1;
	}

	max_out_nb_samples = out_nb_samples;
    }

    // do the actual audio data resampling
    ret = swr_convert (
	this->m_swrctx, resampled_data, max_out_nb_samples, const_cast<const uint8_t**> (this->m_decodeFrame->data),
	this->m_decodeFrame->nb_samples
    );

    // check audio conversion was successful
    if (ret < 0) {
	sLog.error ("swr_convert_error.");
	return -1;
    }

    // Get the required buffer size for the given audio parameters
    resampled_data_size
	= av_samples_get_buffer_size (&out_linesize, out_nb_channels, ret, this->m_audioContext.getFormat (), 1);

    // check audio buffer size
    if (resampled_data_size < 0) {
	sLog.error ("av_samples_get_buffer_size error.");
	return -1;
    }

    // copy the resampled data to the output buffer up to out_size bytes
    memcpy (out_buf, resampled_data[0], std::min (resampled_data_size, out_size));

    // memory cleanup
    if (resampled_data) {
	// free memory block and set pointer to NULL
	av_freep (&resampled_data[0]);
    }

    av_freep (&resampled_data);

    return resampled_data_size;
}

int AudioStream::decodeFrame (uint8_t* audioBuffer, const int bufferSize) {
    const SDLMutexGuard decoderLock (this->m_decoderMutex);

    while (this->m_audioContext.getApplicationContext ().state.general.keepRunning && !this->m_stopped
	   && this->isInitialized ()) {
	int ret = avcodec_receive_frame (this->getContext (), this->m_decodeFrame);

	if (ret == 0) {
	    const int dataSize = this->resampleAudio (audioBuffer, bufferSize);

	    if (dataSize > 0) {
		return dataSize;
	    }
	    if (dataSize == 0) {
		// nothing usable in this frame, try the next one
		continue;
	    }

	    return -1;
	}

	if (ret == AVERROR_EOF) {
	    // The decoder is empty and the reader already reached EOF.
	    break;
	}

	if (ret != AVERROR (EAGAIN)) {
	    return -1;
	}

	// The decoder needs more input. This runs on the SDL audio thread while
	// SDLAudioDriver holds its stream-list mutex, so never wait here: a
	// blocking dequeue would also block removeStream() on the render thread.
	if (this->m_decodePacket->size > 0) {
	    ret = avcodec_send_packet (this->getContext (), this->m_decodePacket);

	    if (ret == 0) {
		av_packet_unref (this->m_decodePacket);
		continue;
	    }
	    if (ret == AVERROR (EAGAIN)) {
		// The decoder still has frames buffered; retry after receiving them.
		continue;
	    }

	    return -1;
	}

	if (!this->dequeuePacket ()) {
	    // No packet right now. The reader is just behind, so let the next
	    // callback retry instead of sleeping while holding the driver lock.
	    if (!this->m_finished.load ()) {
		break;
	    }

	    // The reader is gone. Send a flush packet so frames the decoder still
	    // buffers (for example the tail of a one-shot sound) are not lost.
	    ret = avcodec_send_packet (this->getContext (), nullptr);

	    if (ret == 0 || ret == AVERROR (EAGAIN)) {
		continue;
	    }
	    if (ret == AVERROR_EOF) {
		break;
	    }

	    return -1;
	}
    }

    return 0;
}

AudioContext& AudioStream::getAudioContext () const { return this->m_audioContext; }