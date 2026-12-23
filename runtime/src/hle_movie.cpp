// movie::Decoder (the SDK's movie library, subsdk0) for video. The library itself runs recompiled: it reads the MP4 and
// decodes AAC in software. Its video decoder drives the console's NVDEC, so here a video movie::Decoder is ours, on
// FFmpeg. Games only import the constructor and call the rest through the object's virtual table, which is where ours
// goes in; an audio decoder is still built by the library's own constructor.
//
// Status codes, buffer formats and metadata keys follow the library (NintendoSDK_movie 17.5.9).
#include <nx/runtime.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#ifdef NX_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}
#endif

namespace nx {
namespace {

enum Status : uint32_t {
    kOk = 0,
    kErrorNotReady = 0x100C,
    kErrorBadValue = 0x100B,
    kErrorNoOutput = 0x100E,
    kErrorNoInput = 0x1011,
    kErrorBadIndex = 0x1006,
    kErrorInvalidOperation = 0x2002,
    kErrorUnsupported = 0x4000,
};

// movie::DecoderType: 1 AVC, 2 VP8, 3 VP9, 4 AAC, 5 Vorbis.
constexpr uint32_t kTypeAvc = 1, kLastVideoType = 3;
// movie::DecoderMode. In NVN mode a frame goes straight into an NVNtexture of the game, as RGBA.
constexpr uint32_t kModeNvn = 2;
// movie::DecoderOutputFormat, in the other mode (1 is PCM, 3 the NVN texture).
constexpr uint32_t kFormatRgba = 2;
constexpr uint32_t kFlagEndOfStream = 4;

// ---- guest objects ------------------------------------------------------------------------------------------------

// Calls a function of the guest's (by symbol) from inside an HLE function.
template <typename... Args>
uint64_t guest(CPU& c, const char* symbol, Args... args) {
    uint64_t f = find_symbol(symbol);
    if (!f && hle_lookup(symbol)) f = hle_address(symbol);
    if (!f) fatal("movie: the guest has no %s", symbol);
    const uint64_t lr = c.x[30];
    int k = 0;
    ((c.x[k++] = uint64_t(args)), ...);
    guest_call(c, f);
    c.x[30] = lr;
    return c.x[0];
}

uint64_t ptr(const void* p) { return reinterpret_cast<uint64_t>(p); }

void set_int(CPU& c, uint64_t media_data, const char* key, int32_t v) {
    guest(c, "_ZN5movie9MediaData8SetInt32EPKci", media_data, ptr(key), uint32_t(v));
}

int32_t get_int(CPU& c, uint64_t media_data, const char* key, int32_t missing) {
    int32_t v = missing;
    return guest(c, "_ZNK5movie9MediaData9FindInt32EPKcPi", media_data, ptr(key), ptr(&v)) & 1 ? v : missing;
}

// movie::Buffer: {int offset, int size, ..., u64 capacity +0x18, void* data +0x28}.
struct GuestBuffer {
    uint64_t at;
    uint8_t* data() const { return reinterpret_cast<uint8_t*>(ld<uint64_t>(at + 0x28)); }
    uint64_t capacity() const { return ld<uint64_t>(at + 0x18); }
    int32_t offset() const { return ld<int32_t>(at); }
    int32_t size() const { return ld<int32_t>(at + 4); }
    void range(int32_t offset, int32_t size) const { st<int32_t>(at, offset), st<int32_t>(at + 4, size); }
};

#ifdef NX_FFMPEG

// ---- the decoder --------------------------------------------------------------------------------------------------

constexpr int kInputs = 4, kOutputs = 6;

// NX_MOVIE_SECONDS=<n> ends every movie there, so that an unattended test gets past the ones that cannot be skipped.
int64_t test_limit_us() {
    static const int64_t limit = [] {
        const char* e = std::getenv("NX_MOVIE_SECONDS");
        return e ? int64_t(std::atof(e) * 1e6) : INT64_MAX;
    }();
    return limit;
}

struct VideoDecoder {
    std::mutex mu;
    uint32_t type = 0, format = 0, mode = 0;
    uint64_t events = 0;  // DecoderEvents: {input available, output available, format changed, error} nn::os events
    int width = 0, height = 0;
    bool running = false, draining = false, ended = false;

    AVCodecContext* codec = nullptr;
    SwsContext* scaler = nullptr;
    std::vector<uint8_t> extradata, rgba;

    std::array<std::vector<uint8_t>, kInputs> input;
    std::deque<int> free_inputs;  // the client may take these
    struct Packet {
        int index, offset, size;
        int64_t pts;
        uint32_t flags;
    };
    std::deque<Packet> packets;  // sent by the client, not yet taken by the codec

    struct Output {
        AVFrame* frame = nullptr;  // null for the end of the stream
        int64_t pts = 0;
        uint32_t flags = 0;
        bool used = false;
    };
    std::array<Output, kOutputs> output;
    std::deque<int> ready;  // decoded, in order; the client has not taken them yet
    int64_t last_pts = 0;

    ~VideoDecoder() {
        clear();
        avcodec_free_context(&codec);
        sws_freeContext(scaler);
    }

    void release(int k) {
        av_frame_free(&output[size_t(k)].frame);
        output[size_t(k)] = {};
    }

    void clear() {
        free_inputs.clear(), packets.clear(), ready.clear();
        for (int k = 0; k < kOutputs; k++) release(k);
        draining = ended = false;
        last_pts = 0;
    }

    int free_output() const {
        for (int k = 0; k < kOutputs; k++)
            if (!output[size_t(k)].used) return k;
        return -1;
    }

    bool open() {
        avcodec_free_context(&codec);
        const AVCodec* found = avcodec_find_decoder(AV_CODEC_ID_H264);
        if (!found) return false;
        codec = avcodec_alloc_context3(found);
        codec->width = width, codec->height = height;
        codec->thread_count = 4;
        if (!extradata.empty()) {
            codec->extradata = static_cast<uint8_t*>(av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
            std::memcpy(codec->extradata, extradata.data(), extradata.size());
            codec->extradata_size = int(extradata.size());
        }
        return avcodec_open2(codec, found, nullptr) == 0;
    }

    struct News {
        bool input = false, output = false;
    };

    // Moves packets into the codec and frames out of it, as far as the free output buffers allow.
    News pump() {
        News news;
        if (!running || !codec) return news;
        for (bool more = true; more;) {
            more = false;
            const int slot = free_output();
            if (slot >= 0 && !ended) {
                AVFrame* f = av_frame_alloc();
                const int r = last_pts > test_limit_us() ? AVERROR_EOF : avcodec_receive_frame(codec, f);
                if (r == 0) {
                    last_pts = f->pts != AV_NOPTS_VALUE ? f->pts : last_pts;
                    width = f->width, height = f->height;
                    output[size_t(slot)] = {f, last_pts, 0, true};
                } else {
                    av_frame_free(&f);
                    if (r == AVERROR_EOF) {  // an empty buffer with the flag closes the stream
                        ended = true;
                        output[size_t(slot)] = {nullptr, last_pts, kFlagEndOfStream, true};
                    }
                }
                if (r == 0 || r == AVERROR_EOF) {
                    ready.push_back(slot);
                    news.output = more = true;
                }
            }
            if (!packets.empty() && !draining) {
                const Packet p = packets.front();
                const std::vector<uint8_t>& from = input[size_t(p.index)];
                int r = 0;
                if (p.size > 0 && !ended) {
                    AVPacket* pkt = av_packet_alloc();
                    if (av_new_packet(pkt, p.size) == 0) {
                        std::memcpy(pkt->data, from.data() + p.offset, size_t(p.size));
                        pkt->pts = p.pts;
                        r = avcodec_send_packet(codec, pkt);
                    }
                    av_packet_free(&pkt);
                }
                if (r == AVERROR(EAGAIN)) continue;  // it wants its frames taken first
                if (r < 0) {
                    static int logged = 0;
                    char text[AV_ERROR_MAX_STRING_SIZE] = {};
                    av_strerror(r, text, sizeof text);
                    if (logged++ < 10) log("movie: video packet at %lld us: %s", (long long)p.pts, text);
                }
                if (p.flags & kFlagEndOfStream) {
                    avcodec_send_packet(codec, nullptr);
                    draining = true;
                }
                packets.pop_front();
                free_inputs.push_back(p.index);
                news.input = more = true;
            }
        }
        return news;
    }

    // The frame's colours as RGBA, `stride` bytes per row.
    bool to_rgba(const AVFrame* f, uint8_t* to, int stride) {
        scaler = sws_getCachedContext(scaler, f->width, f->height, AVPixelFormat(f->format), f->width, f->height,
                                      AV_PIX_FMT_RGBA, SWS_BILINEAR | SWS_ACCURATE_RND, nullptr, nullptr, nullptr);
        if (!scaler) return false;
        int matrix = f->colorspace;
        if (matrix == AVCOL_SPC_UNSPECIFIED) matrix = f->height >= 720 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
        const int* yuv = sws_getCoefficients(matrix);
        sws_setColorspaceDetails(scaler, yuv, f->color_range == AVCOL_RANGE_JPEG, yuv, 1, 0, 1 << 16, 1 << 16);
        uint8_t* planes[] = {to};
        const int strides[] = {stride};
        return sws_scale(scaler, f->data, f->linesize, 0, f->height, planes, strides) == f->height;
    }
};

VideoDecoder& self(CPU& c) { return *reinterpret_cast<VideoDecoder*>(ld<uint64_t>(c.x[0] + 8)); }

// Signals the client's events after a change. The decoder's lock must be free: the guest runs here.
void notify(CPU& c, const VideoDecoder& d, VideoDecoder::News news) {
    if (!d.events) return;
    const uint64_t events[] = {news.input ? ld<uint64_t>(d.events) : 0, news.output ? ld<uint64_t>(d.events + 8) : 0};
    for (uint64_t e : events)
        if (e) guest(c, "_ZN2nn2os11SignalEventEPNS0_9EventTypeE", e);
}

// ---- virtual functions --------------------------------------------------------------------------------------------

void Destroy(CPU& c) {
    delete &self(c);
    st<uint64_t>(c.x[0] + 8, 0);
}

void DestroyAndDelete(CPU& c) {
    const uint64_t object = c.x[0];
    Destroy(c);
    guest(c, "_ZdlPv", object);
}

void Configure(CPU& c) {
    VideoDecoder& d = self(c);
    const uint64_t md = c.x[1];
    if (!md) return void(c.x[0] = kErrorBadValue);
    std::unique_lock lk(d.mu);
    d.width = get_int(c, md, "width", 0), d.height = get_int(c, md, "height", 0);
    // The parameter sets, each with its start code.
    d.extradata.clear();
    for (const char* key : {"csd-0", "csd-1"}) {
        uint64_t buffer = 0;
        if (!(guest(c, "_ZNK5movie9MediaData10FindBufferEPKcPPNS_6BufferE", md, ptr(key), ptr(&buffer)) & 1) || !buffer)
            continue;
        const GuestBuffer b{buffer};
        if (b.data() && b.size() > 0)
            d.extradata.insert(d.extradata.end(), b.data() + b.offset(), b.data() + b.offset() + b.size());
    }
    const size_t frame = size_t(std::max(d.width, 0)) * size_t(std::max(d.height, 0)) * 3 / 2;
    const size_t size = std::max({frame, size_t(std::max(get_int(c, md, "max-input-size", 0), 0)), size_t(1) << 20});
    for (auto& i : d.input) i.assign(size, 0);
    const bool ok = d.open();
    log("movie: H.264 video %dx%d, %zu bytes of parameter sets, output %s: %s", d.width, d.height, d.extradata.size(),
        d.mode == kModeNvn ? "to NVN textures" : "to memory", ok ? "ready" : "FFmpeg cannot open the decoder");
    c.x[0] = ok ? kOk : kErrorUnsupported;
}

void RegisterClientEvents(CPU& c) {
    self(c).events = c.x[1];
    c.x[0] = kOk;
}

void Start(CPU& c) {
    VideoDecoder& d = self(c);
    VideoDecoder::News news;
    {
        std::lock_guard lk(d.mu);
        if (!d.codec) return void(c.x[0] = kErrorInvalidOperation);
        if (!d.running) {
            d.running = true;
            d.free_inputs.clear();
            for (int k = 0; k < kInputs; k++) d.free_inputs.push_back(k);
            news.input = true;
        }
    }
    notify(c, d, news);
    c.x[0] = kOk;
}

// Flushing also needs a Start before the buffers flow again, as with the library's (an asynchronous MediaCodec).
void Flush(CPU& c) {
    VideoDecoder& d = self(c);
    std::lock_guard lk(d.mu);
    d.running = false;
    d.clear();
    if (d.codec) avcodec_flush_buffers(d.codec);
    c.x[0] = kOk;
}

void Reset(CPU& c) {
    VideoDecoder& d = self(c);
    std::lock_guard lk(d.mu);
    d.running = false;
    d.clear();
    avcodec_free_context(&d.codec);
    c.x[0] = kOk;
}

void AcquireInputBufferIndex(CPU& c) {  // (int* index, int* others available)
    VideoDecoder& d = self(c);
    const uint64_t index = c.x[1], others = c.x[2];
    if (!index || !others) return void(c.x[0] = kErrorBadValue);
    std::lock_guard lk(d.mu);
    st<int32_t>(index, -1), st<int32_t>(others, 0);
    if (d.free_inputs.empty()) return void(c.x[0] = kErrorNoInput);
    st<int32_t>(index, d.free_inputs.front());
    d.free_inputs.pop_front();
    st<int32_t>(others, int32_t(d.free_inputs.size()));
    c.x[0] = kOk;
}

void GetInputBuffer(CPU& c) {  // (int index, Buffer*)
    VideoDecoder& d = self(c);
    const uint32_t index = uint32_t(c.x[1]);
    const uint64_t buffer = c.x[2];
    if (!buffer || index >= kInputs) return void(c.x[0] = kErrorBadValue);
    std::vector<uint8_t>& data = d.input[index];
    guest(c, "_ZN5movie6Buffer18SetDataAndCapacityEPvm", buffer, ptr(data.data()), data.size());
    GuestBuffer{buffer}.range(0, int32_t(data.size()));
    c.x[0] = kOk;
}

void SendInputBufferForDecode(CPU& c) {  // (int index, int offset, int size, int64_t us, uint32_t flags)
    VideoDecoder& d = self(c);
    const VideoDecoder::Packet p{int32_t(c.x[1]), int32_t(c.x[2]), int32_t(c.x[3]), int64_t(c.x[4]), uint32_t(c.x[5])};
    if (uint32_t(p.index) >= kInputs || p.offset < 0 || p.size < 0 ||
        size_t(p.offset) + size_t(p.size) > d.input[size_t(p.index)].size())
        return void(c.x[0] = kErrorBadValue);
    VideoDecoder::News news;
    {
        std::lock_guard lk(d.mu);
        if (d.running) {  // (a buffer sent after a flush is of the old position)
            d.packets.push_back(p);
            news = d.pump();
        }
    }
    notify(c, d, news);
    c.x[0] = kOk;
}

void AcquireOutputBufferIndex(CPU& c) {  // (int* index, int64_t* us, uint32_t* flags, int* others available)
    VideoDecoder& d = self(c);
    const uint64_t index = c.x[1], pts = c.x[2], flags = c.x[3], others = c.x[4];
    if (!index || !pts || !flags || !others) return void(c.x[0] = kErrorBadValue);
    std::lock_guard lk(d.mu);
    st<int32_t>(index, -1), st<int64_t>(pts, 0), st<uint32_t>(flags, 0), st<int32_t>(others, 0);
    if (d.ready.empty()) return void(c.x[0] = kErrorNoOutput);
    const int k = d.ready.front();
    d.ready.pop_front();
    st<int32_t>(index, k), st<int64_t>(pts, d.output[size_t(k)].pts), st<uint32_t>(flags, d.output[size_t(k)].flags);
    st<int32_t>(others, int32_t(d.ready.size()));
    c.x[0] = kOk;
}

uint32_t release_output(CPU& c, VideoDecoder& d, uint32_t index) {
    VideoDecoder::News news;
    {
        std::lock_guard lk(d.mu);
        if (index >= kOutputs) return kErrorBadValue;
        if (!d.output[index].used || std::find(d.ready.begin(), d.ready.end(), int(index)) != d.ready.end()) return kOk;
        d.release(int(index));
        news = d.pump();
    }
    notify(c, d, news);
    return kOk;
}

void ReleaseOutputBufferIndex(CPU& c) { c.x[0] = release_output(c, self(c), uint32_t(c.x[1])); }

// Everything a client reads about a frame. NV12 frames are packed: the stride is the width.
void write_format(CPU& c, const VideoDecoder& d, uint64_t md) {
    set_int(c, md, "width", d.width), set_int(c, md, "height", d.height);
    set_int(c, md, "crop-width", d.width), set_int(c, md, "crop-height", d.height);
    set_int(c, md, "nv12-y-stride", d.width), set_int(c, md, "nv12-uv-stride", d.width);
    set_int(c, md, "nv12-y-offset", 0), set_int(c, md, "nv12-uv-offset", d.width * d.height);
}

void GetOutputFormat(CPU& c) {  // (MediaData*)
    VideoDecoder& d = self(c);
    const uint64_t md = c.x[1];
    if (md) write_format(c, d, md);
    c.x[0] = md ? kOk : kErrorBadValue;
}

void GetOutputBufferFormat(CPU& c) {  // (int index, MediaData*)
    VideoDecoder& d = self(c);
    const uint64_t md = c.x[2];
    if (md) write_format(c, d, md);
    c.x[0] = md ? kOk : kErrorBadValue;
}

void GetOutputBufferSize(CPU& c) {  // (int* bytes, int* buffers)
    const VideoDecoder& d = self(c);
    if (!c.x[1] || !c.x[2]) return void(c.x[0] = kErrorBadValue);
    if (d.mode == kModeNvn) return void(c.x[0] = kErrorBadIndex);
    st<int32_t>(c.x[2], 1);
    st<int32_t>(c.x[1], d.format == kFormatRgba ? d.width * d.height * 4 : d.width * d.height * 3 / 2);
    c.x[0] = kOk;
}

// Fills an NVNtexture of the game.
void write_texture(CPU& c, VideoDecoder& d, const AVFrame* f, uint64_t texture) {
    d.rgba.resize(size_t(f->width) * size_t(f->height) * 4);
    if (!d.to_rgba(f, d.rgba.data(), f->width * 4)) return;
    const int32_t w = std::min(f->width, int(guest(c, "nvnTextureGetWidth", texture)));
    const int32_t h = std::min(f->height, int(guest(c, "nvnTextureGetHeight", texture)));
    const int32_t region[6] = {0, 0, 0, w, h, 1};
    guest(c, "nvnTextureWriteTexelsStrided", texture, 0, ptr(region), ptr(d.rgba.data()), f->width * 4, d.rgba.size());
}

uint32_t write_memory(const VideoDecoder& d, const AVFrame* f, const GuestBuffer& b, VideoDecoder& scaler) {
    const size_t w = size_t(f->width), h = size_t(f->height), cw = (w + 1) / 2, ch = (h + 1) / 2;
    const bool rgba = d.format == kFormatRgba;
    const size_t size = rgba ? w * h * 4 : w * h + cw * ch * 2;
    if (!b.data() || b.capacity() < size) return kErrorBadValue;
    if (rgba) {
        scaler.to_rgba(f, b.data(), int(w) * 4);
    } else {
        for (size_t y = 0; y < h; y++) std::memcpy(b.data() + y * w, f->data[0] + ptrdiff_t(y) * f->linesize[0], w);
        for (size_t y = 0; y < ch; y++) {
            uint8_t* to = b.data() + w * h + y * cw * 2;
            const uint8_t *u = f->data[1] + ptrdiff_t(y) * f->linesize[1], *v = f->data[2] + ptrdiff_t(y) * f->linesize[2];
            for (size_t x = 0; x < cw; x++) to[2 * x] = u[x], to[2 * x + 1] = v[x];
        }
    }
    b.range(0, int32_t(size));
    return kOk;
}

uint32_t output_buffer(CPU& c, VideoDecoder& d, uint32_t index, uint64_t buffer) {
    if (!buffer || index >= kOutputs) return kErrorBadValue;
    const GuestBuffer b{buffer};
    AVFrame* f = nullptr;
    {
        std::lock_guard lk(d.mu);
        if (d.output[index].frame) f = av_frame_clone(d.output[index].frame);
    }
    if (!f) {  // the end of the stream has no picture
        b.range(0, 0);
        return kOk;
    }
    uint32_t rc = kOk;
    if (d.mode == kModeNvn) {
        // The buffer's data is the texture, and handing out the frame also releases it.
        if (const uint64_t texture = ptr(b.data())) write_texture(c, d, f, texture);
        rc = release_output(c, d, index);
    } else {
        rc = write_memory(d, f, b, d);
    }
    av_frame_free(&f);
    return rc;
}

void GetOutputBuffer(CPU& c) {  // (int index, Buffer*)
    c.x[0] = output_buffer(c, self(c), uint32_t(c.x[1]), c.x[2]);
}

void GetOutputBufferAndFormat(CPU& c) {  // (int index, Buffer*, MediaData*)
    VideoDecoder& d = self(c);
    const uint32_t index = uint32_t(c.x[1]);
    const uint64_t buffer = c.x[2], md = c.x[3];
    if (md) write_format(c, d, md);
    c.x[0] = output_buffer(c, d, index, buffer);
}

void GetLastError(CPU& c) { c.x[0] = kOk; }

// The virtual table, in the order of movie::Decoder's.
struct Method {
    const char* name;
    HleFn fn;
};
constexpr Method kMethods[] = {
    {"movie video: ~Decoder", Destroy},
    {"movie video: delete Decoder", DestroyAndDelete},
    {"movie video: Configure", Configure},
    {"movie video: RegisterClientEvents", RegisterClientEvents},
    {"movie video: GetOutputFormat", GetOutputFormat},
    {"movie video: Start", Start},
    {"movie video: Stop", Flush},
    {"movie video: Reset", Reset},
    {"movie video: Flush", Flush},
    {"movie video: AcquireInputBufferIndex", AcquireInputBufferIndex},
    {"movie video: GetInputBuffer", GetInputBuffer},
    {"movie video: SendInputBufferForDecode", SendInputBufferForDecode},
    {"movie video: AcquireOutputBufferIndex", AcquireOutputBufferIndex},
    {"movie video: GetOutputBuffer", GetOutputBuffer},
    {"movie video: GetOutputBufferSize", GetOutputBufferSize},
    {"movie video: ReleaseOutputBufferIndex", ReleaseOutputBufferIndex},
    {"movie video: GetLastError", GetLastError},
    {"movie video: GetOutputBuffer (format)", GetOutputBufferAndFormat},
    {"movie video: GetOutputBufferFormat", GetOutputBufferFormat},
};

uint64_t video_vtable() {
    static const uint64_t table = [] {
        const uint64_t t = kernel_alloc(sizeof kMethods / sizeof *kMethods * 8);
        for (size_t k = 0; k < sizeof kMethods / sizeof *kMethods; k++)
            st<uint64_t>(t + 8 * k, hle_address_or(kMethods[k].name, kMethods[k].fn));
        return t;
    }();
    return table;
}

#endif  // NX_FFMPEG

// Decoder(DecoderType, DecoderOutputFormat, DecoderMode, int thread priority)
void DecoderConstructor(CPU& c) {
    const uint32_t type = uint32_t(c.x[1]);
#ifdef NX_FFMPEG
    if (type == kTypeAvc) {
        auto* d = new VideoDecoder;
        d->type = type, d->format = uint32_t(c.x[2]), d->mode = uint32_t(c.x[3]);
        st<uint64_t>(c.x[0], video_vtable());
        st<uint64_t>(c.x[0] + 8, ptr(d));
        return;
    }
#endif
    if (type <= kLastVideoType) log("movie: no decoder for video type %u in this build", type);
    // (the exported symbol; the HLE only stands in for other modules' imports of it)
    guest_call(c, find_symbol("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi"));
}

}  // namespace

NX_HLE("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi", DecoderConstructor);

}  // namespace nx
