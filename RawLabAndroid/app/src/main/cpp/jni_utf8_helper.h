#pragma once

#include "sony2fuji/ffi/sony2fuji_c.h"
#include <jni.h>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace rawlab::jni_domain {

struct BlobGuard {
    sony2fuji_blob value{};
    BlobGuard() = default;
    BlobGuard(const BlobGuard&) = delete;
    BlobGuard& operator=(const BlobGuard&) = delete;
    ~BlobGuard() { sony2fuji_release_blob(&value); }

    std::string toString() const {
        if (!value.data || value.size_bytes == 0) return {};
        return std::string(static_cast<const char*>(value.data), value.size_bytes);
    }

    jbyteArray toByteArray(JNIEnv* env) const {
        const jsize len = static_cast<jsize>(value.size_bytes);
        jbyteArray arr = env->NewByteArray(len);
        if (!arr) return nullptr;
        if (len > 0 && value.data) {
            env->SetByteArrayRegion(arr, 0, len, static_cast<const jbyte*>(value.data));
        }
        return arr;
    }
};

inline std::string fromJString(JNIEnv* env, jstring s) {
    if (!s) return {};
    const jsize len = env->GetStringLength(s);
    if (len == 0) return {};
    const jchar* chars = env->GetStringChars(s, nullptr);
    if (!chars) return {};
    std::string out;
    out.reserve(static_cast<size_t>(len));
    for (jsize i = 0; i < len; ++i) {
        uint32_t cp = chars[i];
        if (cp >= 0xD800u && cp <= 0xDBFFu && i + 1 < len) {
            const uint32_t lo = chars[i + 1];
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                ++i;
            }
        }
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    env->ReleaseStringChars(s, chars);
    return out;
}

inline jstring toJString(JNIEnv* env, const char* data, size_t len) {
    if (!data || len == 0) return env->NewString(nullptr, 0);
    std::vector<jchar> utf16;
    utf16.reserve(len);
    const auto* p = reinterpret_cast<const unsigned char*>(data);
    size_t i = 0;
    while (i < len) {
        uint32_t cp = 0xFFFDu;
        const unsigned char b0 = p[i];
        if (b0 < 0x80u) {
            cp = b0;
            i += 1;
        } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < len) {
            cp = ((b0 & 0x1Fu) << 6) | (p[i + 1] & 0x3Fu);
            i += 2;
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < len) {
            cp = ((b0 & 0x0Fu) << 12) | ((p[i + 1] & 0x3Fu) << 6) | (p[i + 2] & 0x3Fu);
            i += 3;
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < len) {
            cp = ((b0 & 0x07u) << 18) | ((p[i + 1] & 0x3Fu) << 12) |
                 ((p[i + 2] & 0x3Fu) << 6) | (p[i + 3] & 0x3Fu);
            i += 4;
        } else {
            i += 1;
        }
        if (cp <= 0xFFFFu) {
            utf16.push_back(static_cast<jchar>(cp));
        } else {
            cp -= 0x10000u;
            utf16.push_back(static_cast<jchar>(0xD800u + (cp >> 10)));
            utf16.push_back(static_cast<jchar>(0xDC00u + (cp & 0x3FFu)));
        }
    }
    return env->NewString(utf16.data(), static_cast<jsize>(utf16.size()));
}

inline jstring toJString(JNIEnv* env, const std::string& s) {
    return toJString(env, s.data(), s.size());
}

inline jstring blobToJString(JNIEnv* env, const BlobGuard& blob) {
    return toJString(env, static_cast<const char*>(blob.value.data), blob.value.size_bytes);
}

inline void throwNativeException(
    JNIEnv* env,
    const char* exceptionClass,
    sony2fuji_status status,
    const std::string& message
) {
    if (env->ExceptionCheck()) return;
    jclass exCls = env->FindClass(exceptionClass);
    if (!exCls) {
        env->ExceptionClear();
        jclass ioCls = env->FindClass("java/io/IOException");
        if (ioCls) env->ThrowNew(ioCls, message.c_str());
        return;
    }
    jmethodID ctor = env->GetMethodID(exCls, "<init>", "(ILjava/lang/String;)V");
    if (!ctor) {
        env->ExceptionClear();
        env->ThrowNew(exCls, message.c_str());
        return;
    }
    jstring jMsg = toJString(env, message);
    jobject ex = env->NewObject(exCls, ctor, static_cast<jint>(status), jMsg);
    if (jMsg) env->DeleteLocalRef(jMsg);
    if (ex) {
        env->Throw(static_cast<jthrowable>(ex));
    }
}

} // namespace rawlab::jni_domain
