#include "jni_internal.h"
#include "codecs/raster/file_detect.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <istream>
#include <limits>
#include <streambuf>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace rawlab::jni;

class OptionalUtfChars {
public:
    OptionalUtfChars(JNIEnv* env, jstring value) : env_(env), value_(value) {
        if (env_ && value_) {
            chars = env_->GetStringUTFChars(value_, nullptr);
        }
    }
    ~OptionalUtfChars() {
        if (env_ && value_ && chars) {
            env_->ReleaseStringUTFChars(value_, chars);
        }
    }
    OptionalUtfChars(const OptionalUtfChars&) = delete;
    OptionalUtfChars& operator=(const OptionalUtfChars&) = delete;

    const char* chars = nullptr;

private:
    JNIEnv* env_ = nullptr;
    jstring value_ = nullptr;
};

class PreadStreamBuf final : public std::streambuf {
public:
    PreadStreamBuf(int fd, uint64_t size) : fd_(fd), size_(size) {}

protected:
    pos_type seekoff(off_type off, std::ios_base::seekdir dir, std::ios_base::openmode which) override {
        if ((which & std::ios_base::in) == 0) {
            return pos_type(off_type(-1));
        }
        int64_t base = 0;
        if (dir == std::ios_base::beg) {
            base = 0;
        } else if (dir == std::ios_base::cur) {
            base = static_cast<int64_t>(pos_) - static_cast<int64_t>(egptr() - gptr());
        } else if (dir == std::ios_base::end) {
            base = static_cast<int64_t>(size_);
        } else {
            return pos_type(off_type(-1));
        }
        const int64_t target = base + static_cast<int64_t>(off);
        if (target < 0 || static_cast<uint64_t>(target) > size_) {
            return pos_type(off_type(-1));
        }
        pos_ = static_cast<uint64_t>(target);
        setg(nullptr, nullptr, nullptr);
        return pos_type(static_cast<off_type>(pos_));
    }

    pos_type seekpos(pos_type sp, std::ios_base::openmode which) override {
        return seekoff(off_type(sp), std::ios_base::beg, which);
    }

    std::streamsize xsgetn(char* dst, std::streamsize count) override {
        if (count <= 0) return 0;
        size_t total = 0;
        if (gptr() < egptr()) {
            const size_t avail = static_cast<size_t>(egptr() - gptr());
            const size_t take = std::min(avail, static_cast<size_t>(count));
            std::memcpy(dst, gptr(), take);
            gbump(static_cast<int>(take));
            total += take;
        }
        if (total >= static_cast<size_t>(count) || pos_ >= size_) {
            return static_cast<std::streamsize>(total);
        }
        const uint64_t remaining = size_ - pos_;
        const size_t want = static_cast<size_t>(std::min<uint64_t>(
            remaining, static_cast<uint64_t>(static_cast<size_t>(count) - total)));
        size_t readTotal = 0;
        while (readTotal < want) {
            const ssize_t n = ::pread(
                fd_,
                dst + total + readTotal,
                want - readTotal,
                static_cast<off_t>(pos_ + readTotal));
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            readTotal += static_cast<size_t>(n);
        }
        pos_ += readTotal;
        setg(nullptr, nullptr, nullptr);
        return static_cast<std::streamsize>(total + readTotal);
    }

    int_type underflow() override {
        if (gptr() < egptr()) {
            return traits_type::to_int_type(*gptr());
        }
        if (pos_ >= size_) {
            return traits_type::eof();
        }
        char ch = 0;
        for (;;) {
            const ssize_t n = ::pread(fd_, &ch, 1, static_cast<off_t>(pos_));
            if (n < 0) {
                if (errno == EINTR) continue;
                return traits_type::eof();
            }
            if (n == 0) return traits_type::eof();
            break;
        }
        ++pos_;
        single_ = ch;
        setg(&single_, &single_, &single_ + 1);
        return traits_type::to_int_type(single_);
    }

private:
    int fd_ = -1;
    uint64_t size_ = 0;
    uint64_t pos_ = 0;
    char single_ = 0;
};

} // namespace

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_format_NativeFileDetect_nativeDetectFile(
    JNIEnv* env,
    jobject,
    jstring path,
    jstring hintName,
    jstring hintMime,
    jintArray outResult
) {
    if (!env || !path || !outResult || env->GetArrayLength(outResult) < 2) {
        return JNI_FALSE;
    }
    OptionalUtfChars pathUtf(env, path);
    if (env->ExceptionCheck() || !pathUtf.chars || !*pathUtf.chars) {
        return JNI_FALSE;
    }
    OptionalUtfChars nameUtf(env, hintName);
    if (env->ExceptionCheck()) return JNI_FALSE;
    OptionalUtfChars mimeUtf(env, hintMime);
    if (env->ExceptionCheck()) return JNI_FALSE;

    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    const sony2fuji_status status = sony2fuji_detect_file_kind(
        pathUtf.chars,
        nameUtf.chars,
        mimeUtf.chars,
        &kind,
        &container);
    if (status != SONY2FUJI_STATUS_OK) {
        return JNI_FALSE;
    }
    const jint result[2] = {
        static_cast<jint>(kind),
        static_cast<jint>(container),
    };
    env->SetIntArrayRegion(outResult, 0, 2, result);
    return env->ExceptionCheck() ? JNI_FALSE : JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_format_NativeFileDetect_nativeDetectBytes(
    JNIEnv* env,
    jobject,
    jbyteArray data,
    jint length,
    jstring hintName,
    jstring hintMime,
    jintArray outResult
) {
    if (!env || !outResult || env->GetArrayLength(outResult) < 2 || length < 0) {
        return JNI_FALSE;
    }
    std::vector<uint8_t> bytes;
    if (length > 0) {
        if (!data) return JNI_FALSE;
        const jsize arrayLen = env->GetArrayLength(data);
        const jsize copyLen = std::min<jsize>(arrayLen, static_cast<jsize>(length));
        if (copyLen > 0) {
            bytes.resize(static_cast<size_t>(copyLen));
            env->GetByteArrayRegion(
                data, 0, copyLen, reinterpret_cast<jbyte*>(bytes.data()));
            if (env->ExceptionCheck()) return JNI_FALSE;
        }
    }
    OptionalUtfChars nameUtf(env, hintName);
    if (env->ExceptionCheck()) return JNI_FALSE;
    OptionalUtfChars mimeUtf(env, hintMime);
    if (env->ExceptionCheck()) return JNI_FALSE;

    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    const sony2fuji_status status = sony2fuji_detect_bytes_kind(
        bytes.empty() ? nullptr : bytes.data(),
        bytes.size(),
        nameUtf.chars,
        mimeUtf.chars,
        &kind,
        &container);
    if (status != SONY2FUJI_STATUS_OK) {
        return JNI_FALSE;
    }
    const jint result[2] = {
        static_cast<jint>(kind),
        static_cast<jint>(container),
    };
    env->SetIntArrayRegion(outResult, 0, 2, result);
    return env->ExceptionCheck() ? JNI_FALSE : JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_format_NativeFileDetect_nativeDetectFd(
    JNIEnv* env,
    jobject,
    jint fd,
    jstring hintName,
    jstring hintMime,
    jintArray outResult
) {
    if (!env || !outResult || env->GetArrayLength(outResult) < 2 || fd < 0) {
        return JNI_FALSE;
    }
    OptionalUtfChars nameUtf(env, hintName);
    if (env->ExceptionCheck()) return JNI_FALSE;
    OptionalUtfChars mimeUtf(env, hintMime);
    if (env->ExceptionCheck()) return JNI_FALSE;

    struct stat st{};
    if (::fstat(static_cast<int>(fd), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        return JNI_FALSE;
    }
    const uint64_t rawSize = static_cast<uint64_t>(st.st_size);
    const size_t boundedSize = static_cast<size_t>(std::min<uint64_t>(
        rawSize, static_cast<uint64_t>(std::numeric_limits<size_t>::max())));
    PreadStreamBuf buf(static_cast<int>(fd), static_cast<uint64_t>(boundedSize));
    std::istream stream(&buf);
    const sony2fuji::FileDetection detected = sony2fuji::detectStreamKind(
        stream, boundedSize, nameUtf.chars, mimeUtf.chars);
    if (detected.status != SONY2FUJI_STATUS_OK) {
        return JNI_FALSE;
    }
    const jint result[2] = {
        static_cast<jint>(detected.kind),
        static_cast<jint>(detected.container),
    };
    env->SetIntArrayRegion(outResult, 0, 2, result);
    return env->ExceptionCheck() ? JNI_FALSE : JNI_TRUE;
}
