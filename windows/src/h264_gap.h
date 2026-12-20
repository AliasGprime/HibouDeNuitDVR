#pragma once
// Detects missing frames in an H.264 stream from the slice headers' frame_num.
// When a reference frame is missing, decoders show black (or garbage) until the next key frame;
// it is better to keep the last good picture and wait for that key frame.
#include <cstddef>
#include <cstdint>
#include <vector>

class H264GapDetector {
public:
    enum class Result { Ok, Gap, Unknown };

    // Call for each access unit, in order. Returns Gap when one or more frames are missing before it.
    Result Check(const uint8_t* data, size_t len) {
        int sliceRefIdc = -1, sliceType = -1;
        unsigned frameNum = 0;
        bool idr = false, haveSlice = false;
        ForEachNal(data, len, [&](const uint8_t* nal, size_t n) {
            if (n < 2 || haveSlice) return;
            int type = nal[0] & 0x1f;
            int refIdc = (nal[0] >> 5) & 3;
            if (type == 7) {
                ParseSps(nal + 1, n - 1);
            } else if ((type == 1 || type == 5) && log2MaxFrameNum_ > 0) {
                Bits b(Unescape(nal + 1, n - 1, 16));
                b.Ue();                               // first_mb_in_slice
                sliceType = int(b.Ue());              // slice_type
                b.Ue();                               // pic_parameter_set_id
                frameNum = b.U(log2MaxFrameNum_);     // frame_num
                if (b.Failed()) return;
                sliceRefIdc = refIdc;
                idr = type == 5;
                haveSlice = true;
            }
        });
        (void)sliceType;
        if (!haveSlice) return Result::Unknown;
        Result r = Result::Ok;
        if (idr) {
            r = Result::Ok;
        } else if (havePrev_) {
            unsigned max = 1u << log2MaxFrameNum_;
            unsigned expected = prevWasRef_ ? (prevFrameNum_ + 1) % max : prevFrameNum_;
            if (frameNum != expected) r = Result::Gap;
        }
        havePrev_ = true;
        prevFrameNum_ = frameNum;
        prevWasRef_ = sliceRefIdc != 0;
        return r;
    }

    // Forget the history (after frames were dropped on purpose; the next key frame restarts it).
    void Reset() { havePrev_ = false; }

private:
    class Bits {
    public:
        explicit Bits(std::vector<uint8_t> d) : d_(std::move(d)) {}
        unsigned U(int n) {
            unsigned v = 0;
            for (int i = 0; i < n; i++) v = (v << 1) | Bit();
            return v;
        }
        unsigned Ue() {
            int zeros = 0;
            while (!failed_ && Bit() == 0) if (++zeros > 31) { failed_ = true; return 0; }
            return ((1u << zeros) - 1) + U(zeros);
        }
        bool Failed() const { return failed_; }
    private:
        unsigned Bit() {
            if (pos_ >= d_.size() * 8) { failed_ = true; return 0; }
            unsigned b = (d_[pos_ / 8] >> (7 - pos_ % 8)) & 1;
            pos_++;
            return b;
        }
        std::vector<uint8_t> d_;
        size_t pos_ = 0;
        bool failed_ = false;
    };

    // Removes emulation-prevention bytes (00 00 03) from the first `max` bytes.
    static std::vector<uint8_t> Unescape(const uint8_t* p, size_t n, size_t max) {
        std::vector<uint8_t> out;
        int zeros = 0;
        for (size_t i = 0; i < n && out.size() < max; i++) {
            if (zeros >= 2 && p[i] == 3) { zeros = 0; continue; }
            zeros = p[i] == 0 ? zeros + 1 : 0;
            out.push_back(p[i]);
        }
        return out;
    }

    void ParseSps(const uint8_t* p, size_t n) {
        Bits b(Unescape(p, n, 64));
        unsigned profile = b.U(8);
        b.U(16);                                      // constraint flags, level_idc
        b.Ue();                                       // seq_parameter_set_id
        if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 ||
            profile == 83 || profile == 86 || profile == 118 || profile == 128) {
            return;  // High profiles carry more fields; the DVR only sends Baseline.
        }
        unsigned log2 = b.Ue() + 4;                   // log2_max_frame_num_minus4 + 4
        if (!b.Failed() && log2 <= 16) log2MaxFrameNum_ = int(log2);
    }

    template <typename Fn>
    static void ForEachNal(const uint8_t* d, size_t len, Fn fn) {
        size_t i = 0, start = SIZE_MAX;
        while (i + 3 <= len) {
            if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
                if (start != SIZE_MAX) {
                    size_t end = i;
                    while (end > start && d[end - 1] == 0) end--;  // trailing zero of a 4-byte start code
                    fn(d + start, end - start);
                }
                i += 3;
                start = i;
            } else {
                i++;
            }
        }
        if (start != SIZE_MAX && start < len) {
            size_t end = len;
            while (end > start && d[end - 1] == 0) end--;  // padding to a multiple of 8
            fn(d + start, end - start);
        }
    }

    int log2MaxFrameNum_ = 0;
    bool havePrev_ = false;
    unsigned prevFrameNum_ = 0;
    bool prevWasRef_ = true;
};
