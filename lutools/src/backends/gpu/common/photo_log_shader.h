#pragma once

#include "domain/color/photo_log_math.h"

#include <string>

namespace sony2fuji {

enum class ShaderDialect {
    Metal,
    Hlsl,
    Glsl,
};

#define RAWLAB_LOG_SHADER_STR(...) #__VA_ARGS__
#define RAWLAB_LOG_SHADER_TEXT(body) RAWLAB_LOG_SHADER_STR(body)

inline std::string photoLogShader(ShaderDialect dialect) {
    std::string preamble = "\n";
    switch (dialect) {
    case ShaderDialect::Metal:
        preamble +=
            "#define RAWLAB_FN inline\n"
            "#define RAWLAB_CLAMP01(x) clamp((x), 0.0f, 1.0f)\n"
            "#define RAWLAB_LOG10(x) log10(x)\n"
            "#define RAWLAB_POW(x, y) pow((x), (y))\n";
        break;
    case ShaderDialect::Hlsl:
        preamble +=
            "#define RAWLAB_FN\n"
            "#define RAWLAB_CLAMP01(x) saturate(x)\n"
            "#define RAWLAB_LOG10(x) log10(x)\n"
            "#define RAWLAB_POW(x, y) pow((x), (y))\n";
        break;
    case ShaderDialect::Glsl:
        preamble +=
            "#define RAWLAB_FN\n"
            "#define RAWLAB_CLAMP01(x) clamp((x), 0.0f, 1.0f)\n"
            "#define RAWLAB_LOG10(x) (log(x) / log(10.0f))\n"
            "#define RAWLAB_POW(x, y) pow((x), (y))\n";
        break;
    }
    return preamble + RAWLAB_LOG_SHADER_TEXT(RAWLAB_LOG_FUNCTIONS_BODY) +
        "\n#undef RAWLAB_FN\n"
        "#undef RAWLAB_CLAMP01\n"
        "#undef RAWLAB_LOG10\n"
        "#undef RAWLAB_POW\n";
}

#undef RAWLAB_LOG_SHADER_TEXT
#undef RAWLAB_LOG_SHADER_STR

} // namespace sony2fuji
