#include "domain/effects/photo_atmosphere.h"
#include "domain/effects/photo_clarity_v5.h"
#include "domain/effects/photo_dehaze_v5.h"
#include "domain/geometry/photo_geometry.h"
#include "base/parallel_pixels.h"
#include "base/simd_float.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace sony2fuji {
namespace {
constexpr int analysisLongEdge = 1024;
float smooth(float x) { x=std::clamp(x,0.f,1.f); return x*x*(3-2*x); }
float decode(float x) { return x<=.04045f ? x/12.92f : std::pow((x+.055f)/1.055f,2.4f); }
float luminance(const RGB& p) { return p.g+.2126f*(p.r-p.g)+.0722f*(p.b-p.g); }
bool inGamut(const RGB& p) {
    return p.r>=0 && p.r<=1 && p.g>=0 && p.g<=1 && p.b>=0 && p.b<=1;
}
bool finite(const RGB& p) { return std::isfinite(p.r) && std::isfinite(p.g) && std::isfinite(p.b); }

ImageData analysisImage(const RGB* sourcePixels, int srcWidth, int srcHeight, int sourceWidth, int sourceHeight) {
    const double scale=std::min(1.,double(analysisLongEdge)/std::max(sourceWidth,sourceHeight));
    const int width=std::max(1,int(std::lround(sourceWidth*scale)));
    const int height=std::max(1,int(std::lround(sourceHeight*scale)));
    ImageData result(width,height);
    const double sx=double(srcWidth)/width, sy=double(srcHeight)/height;
    const double invArea=1.0/(sx*sy);
    RGB* dstPixels=result.pixels.data();
    parallelPixelRanges(result.pixels.size(), [&](size_t first, size_t last) {
        for(size_t index=first;index<last;++index) {
            const int y=static_cast<int>(index / width), x=static_cast<int>(index % width);
            const double left=x*sx,right=(x+1)*sx,top=y*sy,bottom=(y+1)*sy;
            const int iy0=int(top), iy1=std::min(srcHeight,int(std::ceil(bottom)));
            const int ix0=int(left), ix1=std::min(srcWidth,int(std::ceil(right)));
            double r=0,g=0,b=0;
            for(int iy=iy0;iy<iy1;++iy) {
                const double wy=std::min(bottom,double(iy+1))-std::max(top,double(iy));
                const RGB* row=sourcePixels+size_t(iy)*srcWidth;
                if(ix1-ix0>=3) {
                    const double wxLeft=std::min(right,double(ix0+1))-std::max(left,double(ix0));
                    const auto& pLeft=row[ix0];
                    const double wLeft=wxLeft*wy;
                    r+=wLeft*decode(std::clamp(pLeft.r,0.f,1.f));
                    g+=wLeft*decode(std::clamp(pLeft.g,0.f,1.f));
                    b+=wLeft*decode(std::clamp(pLeft.b,0.f,1.f));
                    double mr=0,mg=0,mb=0;
                    for(int ix=ix0+1;ix<ix1-1;++ix) {
                        const auto& p=row[ix];
                        mr+=decode(std::clamp(p.r,0.f,1.f));
                        mg+=decode(std::clamp(p.g,0.f,1.f));
                        mb+=decode(std::clamp(p.b,0.f,1.f));
                    }
                    r+=wy*mr; g+=wy*mg; b+=wy*mb;
                    const double wxRight=std::min(right,double(ix1))-std::max(left,double(ix1-1));
                    const auto& pRight=row[ix1-1];
                    const double wRight=wxRight*wy;
                    r+=wRight*decode(std::clamp(pRight.r,0.f,1.f));
                    g+=wRight*decode(std::clamp(pRight.g,0.f,1.f));
                    b+=wRight*decode(std::clamp(pRight.b,0.f,1.f));
                } else {
                    for(int ix=ix0;ix<ix1;++ix) {
                        const double weight=(std::min(right,double(ix+1))-std::max(left,double(ix)))*wy;
                        const auto& p=row[ix];
                        r+=weight*decode(std::clamp(p.r,0.f,1.f));
                        g+=weight*decode(std::clamp(p.g,0.f,1.f));
                        b+=weight*decode(std::clamp(p.b,0.f,1.f));
                    }
                }
            }
            dstPixels[index]=RGB(static_cast<float>(r*invArea),static_cast<float>(g*invArea),static_cast<float>(b*invArea));
        }
    });
    return result;
}
std::vector<float> lumaPlane(const ImageData& image) {
    std::vector<float> result(image.pixels.size());
    const RGB* src = image.pixels.data();
    float* dst = result.data();
    parallelPixelRanges(result.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) dst[i] = luminance(src[i]);
    });
    return result;
}
std::vector<float> mean(const std::vector<float>& in, int width, int height, int radius) {
    std::vector<float> horizontal(in.size()), out(in.size());
    parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const float* srcRow = in.data() + size_t(y) * width;
            float* dstRow = horizontal.data() + size_t(y) * width;
            double sum = 0;
            int right = -1, left = 0;
            for (int x = 0; x < width; ++x) {
                const int end = std::min(width - 1, x + radius), start = std::max(0, x - radius);
                while (right < end) sum += srcRow[++right];
                while (left < start) sum -= srcRow[left++];
                dstRow[x] = static_cast<float>(sum / (end - start + 1));
            }
        }
    });
    static constexpr int kColStrip = 32;
    const int numStrips = (width + kColStrip - 1) / kColStrip;
    parallelRowRanges(numStrips, height * kColStrip, [&](int firstStrip, int lastStrip) {
        for (int s = firstStrip; s < lastStrip; ++s) {
            const int x0 = s * kColStrip;
            const int w = std::min(kColStrip, width - x0);
            double sum[32]{};
            int bottom = -1, top = 0;
            for (int y = 0; y < height; ++y) {
                const int end = std::min(height - 1, y + radius), start = std::max(0, y - radius);
                while (bottom < end) {
                    const float* addRow = horizontal.data() + size_t(++bottom) * width + x0;
                    for (int k = 0; k < w; ++k) sum[k] += addRow[k];
                }
                while (top < start) {
                    const float* subRow = horizontal.data() + size_t(top++) * width + x0;
                    for (int k = 0; k < w; ++k) sum[k] -= subRow[k];
                }
                const int denom = end - start + 1;
                float* dstRow = out.data() + size_t(y) * width + x0;
                for (int k = 0; k < w; ++k) dstRow[k] = static_cast<float>(sum[k] / denom);
            }
        }
    });
    return out;
}
void minLine1D(const float* src, float* dst, int count, int radius, std::vector<int>& q) {
    int head = 0, tail = 0, right = -1;
    for (int i = 0; i < count; ++i) {
        const int end = std::min(count - 1, i + radius);
        while (right < end) {
            ++right;
            const float v = src[right];
            while (tail > head && src[q[tail - 1]] >= v) --tail;
            q[tail++] = right;
        }
        const int start = i - radius;
        while (q[head] < start) ++head;
        dst[i] = src[q[head]];
    }
}
void transposeTiled(const float* src, float* dst, int srcW, int srcH) {
    static constexpr int kTile = 32;
    const int tileRows = (srcH + kTile - 1) / kTile;
    parallelRowRanges(tileRows, srcW * kTile, [&](int firstTileRow, int lastTileRow) {
        for (int tr = firstTileRow; tr < lastTileRow; ++tr) {
            const int y0 = tr * kTile;
            const int y1 = std::min(srcH, y0 + kTile);
            for (int x0 = 0; x0 < srcW; x0 += kTile) {
                const int x1 = std::min(srcW, x0 + kTile);
                for (int y = y0; y < y1; ++y) {
                    const float* srcRow = src + size_t(y) * srcW;
                    for (int x = x0; x < x1; ++x) {
                        dst[size_t(x) * srcH + y] = srcRow[x];
                    }
                }
            }
        }
    });
}
std::vector<float> minimum(const std::vector<float>& in, int width, int height, int radius) {
    std::vector<float> horizontal(in.size()), transposed(in.size()), minTransposed(in.size()), out(in.size());
    parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
        std::vector<int> q(static_cast<size_t>(width));
        for (int y = firstRow; y < lastRow; ++y) {
            minLine1D(in.data() + size_t(y) * width, horizontal.data() + size_t(y) * width, width, radius, q);
        }
    });
    transposeTiled(horizontal.data(), transposed.data(), width, height);
    parallelRowRanges(width, height, [&](int firstCol, int lastCol) {
        std::vector<int> q(static_cast<size_t>(height));
        for (int x = firstCol; x < lastCol; ++x) {
            minLine1D(transposed.data() + size_t(x) * height, minTransposed.data() + size_t(x) * height, height, radius, q);
        }
    });
    transposeTiled(minTransposed.data(), out.data(), height, width);
    return out;
}
struct GuidedField { std::vector<float> slope,intercept,variance; };
GuidedField guided(const std::vector<float>& guide,const std::vector<float>& input,
                   int width,int height,int radius,float epsilon) {
    const auto mI=mean(guide,width,height,radius),mP=mean(input,width,height,radius);
    std::vector<float> ii(guide.size()),ip(guide.size());
    parallelPixelRanges(guide.size(), [&](size_t first, size_t last) {
        for(size_t i=first;i<last;++i) { ii[i]=guide[i]*guide[i]; ip[i]=guide[i]*input[i]; }
    });
    const auto mII=mean(ii,width,height,radius),mIP=mean(ip,width,height,radius);
    GuidedField result; result.variance.resize(guide.size());
    parallelPixelRanges(guide.size(), [&](size_t first, size_t last) {
        for(size_t i=first;i<last;++i) {
            const float variance=std::max(0.f,mII[i]-mI[i]*mI[i]);
            result.variance[i]=variance;
            ii[i]=(mIP[i]-mI[i]*mP[i])/(variance+epsilon);
            ip[i]=mP[i]-ii[i]*mI[i];
        }
    });
    result.slope=mean(ii,width,height,radius); result.intercept=mean(ip,width,height,radius);
    return result;
}
GuidedField guidedSelf(const std::vector<float>& guide, int width, int height, int radius, float epsilon) {
    const auto mI = mean(guide, width, height, radius);
    std::vector<float> ii(guide.size()), ip(guide.size());
    parallelPixelRanges(guide.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) ii[i] = guide[i] * guide[i];
    });
    const auto mII = mean(ii, width, height, radius);
    GuidedField result;
    result.variance.resize(guide.size());
    parallelPixelRanges(guide.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            const float cov = mII[i] - mI[i] * mI[i];
            const float variance = std::max(0.f, cov);
            result.variance[i] = variance;
            ii[i] = cov / (variance + epsilon);
            ip[i] = mI[i] - ii[i] * mI[i];
        }
    });
    result.slope = mean(ii, width, height, radius);
    result.intercept = mean(ip, width, height, radius);
    return result;
}
uint64_t fingerprint(const ImageData& image) noexcept {
    return fingerprintRgbPixels(image.pixels.data(), image.pixels.size());
}
void analyzeDehaze(const ImageData& image,DehazeAnalysis& result,ProcessingVersion version) {
    const int width=image.width,height=image.height;
    const int radius=std::max(1,int(std::lround(std::max(width,height)*.0075)));
    const size_t pixelCount = image.pixels.size();
    std::vector<float> dark(pixelCount);
    parallelPixelRanges(pixelCount, [&](size_t first, size_t last) {
        for(size_t i=first;i<last;++i) {
            const auto& p=image.pixels[i]; dark[i]=std::min({p.r,p.g,p.b});
        }
    });
    dark=minimum(dark,width,height,radius);
    const size_t count=std::max(size_t(1),pixelCount/500);
    auto better=[&](size_t a,size_t b) { return dark[a]!=dark[b] ? dark[a]>dark[b] : a<b; };
    std::vector<size_t> top(count);
    std::iota(top.begin(), top.end(), size_t(0));
    std::make_heap(top.begin(), top.end(), better);
    float worstVal = dark[top.front()];
    size_t worstIdx = top.front();
    for (size_t i = count; i < pixelCount; ++i) {
        const float v = dark[i];
        if (v < worstVal || (v == worstVal && i >= worstIdx)) continue;
        std::pop_heap(top.begin(), top.end(), better);
        top.back() = i;
        std::push_heap(top.begin(), top.end(), better);
        worstIdx = top.front();
        worstVal = dark[worstIdx];
    }
    std::sort(top.begin(), top.end(), better);
    double r=0,g=0,b=0;
    for(size_t i=0;i<count;++i) {
        const auto& p=image.pixels[top[i]]; r+=p.r;g+=p.g;b+=p.b;
    }
    const RGB air(r/count,g/count,b/count);
    const float gray=luminance(air);
    result.airlight=RGB(std::clamp(.85f*gray+.15f*air.r,.1f,.95f),
        std::clamp(.85f*gray+.15f*air.g,.1f,.95f),std::clamp(.85f*gray+.15f*air.b,.1f,.95f));
    const float invAirR = 1.f / result.airlight.r;
    const float invAirG = 1.f / result.airlight.g;
    const float invAirB = 1.f / result.airlight.b;
    parallelPixelRanges(pixelCount, [&](size_t first, size_t last) {
        for(size_t i=first;i<last;++i) {
            const auto& p=image.pixels[i];
            dark[i]=std::min({p.r*invAirR,p.g*invAirG,p.b*invAirB});
        }
    });
    dark=minimum(dark,width,height,radius);
    const float minimumTransmission = usesBasicV3Controls(version) ? .2f : .5f;
    parallelPixelRanges(pixelCount, [&](size_t first, size_t last) {
        for(size_t i=first;i<last;++i) dark[i]=std::clamp(1-.85f*dark[i],minimumTransmission,1.f);
    });
    const auto field=guided(lumaPlane(image),dark,width,height,2*radius,.001f);
    result.width=width; result.height=height; result.slope=field.slope; result.intercept=field.intercept;
    result.variance=field.variance;
    ++result.builds;
}
RGB boundedMove(const RGB& p,const RGB& delta) {
    float scale=1;
    const float values[]={p.r,p.g,p.b},deltas[]={delta.r,delta.g,delta.b};
    for(int c=0;c<3;++c) {
        if(deltas[c]>0) scale=std::min(scale,(1-values[c])/deltas[c]);
        if(deltas[c]<0) scale=std::min(scale,-values[c]/deltas[c]);
    }
    return RGB(p.r+scale*delta.r,p.g+scale*delta.g,p.b+scale*delta.b);
}
RGB softBoundedMove(const RGB& p,const RGB& delta) {
    float pressure=0;
    const float values[]={p.r,p.g,p.b},deltas[]={delta.r,delta.g,delta.b};
    for(int c=0;c<3;++c) {
        if(deltas[c]>0) pressure=std::max(pressure,deltas[c]/(1-values[c]));
        if(deltas[c]<0) pressure=std::max(pressure,-deltas[c]/values[c]);
    }
    const float scale=1/(1+pressure);
    return RGB(p.r+scale*delta.r,p.g+scale*delta.g,p.b+scale*delta.b);
}
void analyzeClarity(const ImageData& analysis, ClarityField& result, ProcessingVersion version) {
    const int width = analysis.width, height = analysis.height;
    const int radius = std::max(1, int(std::lround(std::max(width, height) * .01)));
    const bool basicV3 = usesBasicV3Controls(version);
    auto guide = lumaPlane(analysis);
    if (basicV3) {
        parallelPixelRanges(guide.size(), [&](size_t first, size_t last) {
            for (size_t i = first; i < last; ++i) guide[i] = std::sqrt(std::max(guide[i], 0.f));
        });
    }
    auto medium = basicV3 ? std::move(guide) : mean(guide, width, height, std::max(1, radius / 8));
    const auto base = guidedSelf(medium, width, height, radius, basicV3 ? .02f : .001f);
    std::vector<float> residual(medium.size());
    parallelPixelRanges(medium.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            const float difference = medium[i] - (base.slope[i] * medium[i] + base.intercept[i]);
            const float edge = 1 / (1 + base.variance[i] / .002f);
            residual[i] = basicV3 ? std::clamp(difference, -.15f, .15f) :
                std::clamp(difference, -.08f, .08f) * edge * edge * smooth(std::abs(difference) / .001f);
        }
    });
    result.version = version;
    result.width = width;
    result.height = height;
    result.medium = std::move(medium);
    result.residual = std::move(residual);
    ++result.builds;
}
}

uint64_t fingerprintRgbPixels(const RGB* pixels, size_t pixelCount) noexcept {
    const auto* bytes = reinterpret_cast<const uint8_t*>(pixels);
    const size_t totalBytes = pixels ? (pixelCount * sizeof(RGB)) : 0u;
    uint64_t h0 = 14695981039346656037ull ^ uint64_t(totalBytes);
    uint64_t h1 = 0x9e3779b97f4a7c15ull;
    uint64_t h2 = 0xbf58476d1ce4e5b9ull;
    uint64_t h3 = 0x94d049bb133111ebull;
    constexpr uint64_t kPrime = 1099511628211ull;
    size_t i = 0;
    for (; i + 32 <= totalBytes; i += 32) {
        uint64_t w0, w1, w2, w3;
        std::memcpy(&w0, bytes + i, 8);
        std::memcpy(&w1, bytes + i + 8, 8);
        std::memcpy(&w2, bytes + i + 16, 8);
        std::memcpy(&w3, bytes + i + 24, 8);
        h0 = (h0 ^ w0) * kPrime;
        h1 = (h1 ^ w1) * kPrime;
        h2 = (h2 ^ w2) * kPrime;
        h3 = (h3 ^ w3) * kPrime;
    }
    uint64_t hash = h0 ^ (h1 * 0xbf58476d1ce4e5b9ull) ^ (h2 * 0x94d049bb133111ebull) ^ (h3 * 0x9e3779b97f4a7c15ull);
    for (; i + 8 <= totalBytes; i += 8) {
        uint64_t w;
        std::memcpy(&w, bytes + i, 8);
        hash = (hash ^ w) * kPrime;
    }
    for (; i < totalBytes; ++i) {
        hash = (hash ^ bytes[i]) * kPrime;
    }
    hash ^= hash >> 30;
    hash *= 0xbf58476d1ce4e5b9ull;
    hash ^= hash >> 27;
    hash *= 0x94d049bb133111ebull;
    hash ^= hash >> 31;
    return hash;
}

bool AtmosphereOptions::valid() const {
    return std::isfinite(clarity) && std::abs(clarity)<=1 &&
           std::isfinite(dehaze) && std::abs(dehaze)<=1 &&
           std::isfinite(texture) && std::abs(texture)<=1;
}

const ClarityField& resolveClarityField(const RGB* pixels, int imgWidth, int imgHeight, ClarityField* cache,
    int sourceWidth, int sourceHeight, ProcessingVersion version, ClarityField& scratch, TargetGamut targetGamut) {
    if (usesBasicV5Controls(version))
        return resolveClarityV5Field(pixels, imgWidth, imgHeight, cache, sourceWidth, sourceHeight, targetGamut, scratch);
    auto& state = cache ? *cache : scratch;
    if (!pixels || imgWidth <= 0 || imgHeight <= 0) {
        if (!cache) scratch = {};
        return state;
    }
    if (sourceWidth <= 0 || sourceHeight <= 0) { sourceWidth = imgWidth; sourceHeight = imgHeight; }
    const auto analysis = analysisImage(pixels, imgWidth, imgHeight, sourceWidth, sourceHeight);
    const auto key = fingerprint(analysis);
    if (state.residual.empty() || state.version != version || state.fingerprint != key ||
        state.sourceWidth != sourceWidth || state.sourceHeight != sourceHeight ||
        state.workingWidth != imgWidth || state.workingHeight != imgHeight) {
        analyzeClarity(analysis, state, version);
        state.fingerprint = key; state.version = version; state.targetGamut = targetGamut;
        state.sourceWidth = sourceWidth; state.sourceHeight = sourceHeight;
        state.workingWidth = imgWidth; state.workingHeight = imgHeight;
    }
    return state;
}

const ClarityField& resolveClarityField(const ImageData& image, ClarityField* cache,
    int sourceWidth, int sourceHeight, ProcessingVersion version, ClarityField& scratch, TargetGamut targetGamut) {
    if (image.width <= 0 || image.height <= 0 || image.pixels.size() < size_t(image.width) * image.height) {
        scratch = {};
        return scratch;
    }
    return resolveClarityField(image.pixels.data(), image.width, image.height, cache,
        sourceWidth, sourceHeight, version, scratch, targetGamut);
}

ClarityField buildClarityField(const RGB* pixels, int imgWidth, int imgHeight, int sourceWidth, int sourceHeight, ProcessingVersion version, TargetGamut targetGamut) {
    ClarityField field;
    if (!pixels || imgWidth <= 0 || imgHeight <= 0) return field;
    resolveClarityField(pixels, imgWidth, imgHeight, &field, sourceWidth, sourceHeight, version, field, targetGamut);
    return field;
}

ClarityField buildClarityField(const ImageData& image, int sourceWidth, int sourceHeight, ProcessingVersion version, TargetGamut targetGamut) {
    if (image.width <= 0 || image.height <= 0 || image.pixels.size() < size_t(image.width) * image.height) {
        return {};
    }
    return buildClarityField(image.pixels.data(), image.width, image.height, sourceWidth, sourceHeight, version, targetGamut);
}

void applyClarityRowWithField(const RGB* srcRow, RGB* dstRow, int imgWidth, int y, int imgHeight,
    float amount, const ClarityField& field, const SubRectMap& roiMap) noexcept {
    if (usesBasicV5Controls(field.version)) { applyClarityV5RowWithField(srcRow, dstRow, imgWidth, y, imgHeight, amount, field, roiMap); return; }
    if (amount == 0 || imgWidth <= 0 || imgHeight <= 0 || field.empty()) {
        if (srcRow != dstRow && imgWidth > 0) std::memcpy(dstRow, srcRow, static_cast<size_t>(imgWidth) * sizeof(RGB));
        return;
    }
    const bool basicV3 = usesBasicV3Controls(field.version);
    const bool hasRoi = roiMap.active();
    const int width = field.width, height = field.height;
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    auto linearFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.decode(p.r), srgbLut.decode(p.g), srgbLut.decode(p.b));
    };
    auto encodedFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.encode(std::clamp(p.r, 0.0f, 1.0f)),
                   srgbLut.encode(std::clamp(p.g, 0.0f, 1.0f)),
                   srgbLut.encode(std::clamp(p.b, 0.0f, 1.0f)));
    };
    auto encodedExtendedFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.encode(p.r), srgbLut.encode(p.g), srgbLut.encode(p.b));
    };

    float ay = hasRoi
        ? float(roiMap.sourceY0 + (double(y) + 0.5) * roiMap.sourceSpanY / imgHeight) * height / roiMap.fullHeight - .5f
        : (y + .5f) * height / imgHeight - .5f;
    ay = std::clamp(ay, 0.f, float(height - 1));
    const int y0 = int(ay), y1 = std::min(y0 + 1, height - 1);
    const float dy = ay - y0;
    const float oneMinusDy = 1.0f - dy;
    const float* resRow0 = field.residual.data() + size_t(y0) * width;
    const float* resRow1 = field.residual.data() + size_t(y1) * width;
    const float* medRow0 = basicV3 ? nullptr : (field.medium.data() + size_t(y0) * width);
    const float* medRow1 = basicV3 ? nullptr : (field.medium.data() + size_t(y1) * width);
    const float strength = basicV3 ? (amount > 0 ? 1.36f * amount : -.8f * std::pow(-amount, .75f)) : 0.f;

    for (int x = 0; x < imgWidth; ++x) {
        const RGB encodedPixel = srcRow[x];
        if (!finite(encodedPixel)) {
            dstRow[x] = encodedPixel;
            continue;
        }
        const bool bounded = inGamut(encodedPixel);
        const auto p = linearFast(encodedPixel);
        const float luma = luminance(p);
        float ax = hasRoi
            ? float(roiMap.sourceX0 + (double(x) + 0.5) * roiMap.sourceSpanX / imgWidth) * width / roiMap.fullWidth - .5f
            : (x + .5f) * width / imgWidth - .5f;
        ax = std::clamp(ax, 0.f, float(width - 1));
        const int x0 = int(ax), x1 = std::min(x0 + 1, width - 1);
        const float dx = ax - x0;
        const float oneMinusDx = 1.0f - dx;
        const float residualSample = oneMinusDy * (oneMinusDx * resRow0[x0] + dx * resRow0[x1]) +
            dy * (oneMinusDx * resRow1[x0] + dx * resRow1[x1]);

        if (basicV3) {
            if (luma <= 0) {
                dstRow[x] = encodedPixel;
                continue;
            }
            const float root = std::sqrt(luma);
            const float weight = smooth(root / .1f) * (1 - .6f * smooth((root - .85f) / .15f));
            const float adjusted = std::max(0.f, root + strength * weight * residualSample);
            const float gain = adjusted * adjusted / luma - 1;
            if (bounded) dstRow[x] = encodedFast(boundedMove(p, RGB(p.r * gain, p.g * gain, p.b * gain)));
            else if (gain < 0) dstRow[x] = encodedExtendedFast(RGB(p.r * (1 + gain), p.g * (1 + gain), p.b * (1 + gain)));
            else dstRow[x] = encodedPixel;
            continue;
        }

        const float coarse = oneMinusDy * (oneMinusDx * medRow0[x0] + dx * medRow0[x1]) +
            dy * (oneMinusDx * medRow1[x0] + dx * medRow1[x1]);
        const float fineGuard = 1 - smooth(std::abs(luma - coarse) / .08f);
        const float lightGuard = smooth((luma - .01f) / .12f) * (1 - smooth((luma - .65f) / .3f));
        const float delta = 1.5f * amount * residualSample * fineGuard * lightGuard;
        if (std::abs(delta) < 1e-8f || luma <= 0) {
            dstRow[x] = encodedPixel;
            continue;
        }
        const float gain = std::max(-1.f, delta / luma);
        if (bounded) dstRow[x] = encodedFast(boundedMove(p, RGB(p.r * gain, p.g * gain, p.b * gain)));
        else if (gain < 0) dstRow[x] = encodedExtendedFast(RGB(p.r * (1 + gain), p.g * (1 + gain), p.b * (1 + gain)));
        else dstRow[x] = encodedPixel;
    }
}

void applyClarityWithField(ImageData& image, float amount, const ClarityField& field, const SubRectMap& roiMap) {
    if (amount == 0 || image.width <= 0 || image.height <= 0 || field.empty()) return;
    if (image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) return;
    const int w = image.width, h = image.height;
    parallelRowRanges(h, w, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            RGB* row = image.pixels.data() + size_t(y) * w;
            applyClarityRowWithField(row, row, w, y, h, amount, field, roiMap);
        }
    });
}

void applyClarity(ImageData& image, float amount, int sourceWidth, int sourceHeight, ProcessingVersion version, TargetGamut targetGamut) {
    if (amount == 0 || image.width <= 0 || image.height <= 0) return;
    const auto field = buildClarityField(image, sourceWidth, sourceHeight, version, targetGamut);
    applyClarityWithField(image, amount, field, {});
}

const DehazeAnalysis& resolveDehazeAnalysis(const RGB* pixels, int imgWidth, int imgHeight, DehazeAnalysis* cache,
    int sourceWidth, int sourceHeight, ProcessingVersion version, DehazeAnalysis& scratch, TargetGamut targetGamut) {
    if (usesBasicV5Controls(version))
        return resolveDehazeV5Analysis(pixels, imgWidth, imgHeight, cache, sourceWidth, sourceHeight, targetGamut, scratch);
    auto& state = cache ? *cache : scratch;
    if (!pixels || imgWidth <= 0 || imgHeight <= 0) { scratch = {}; return scratch; }
    if (sourceWidth <= 0 || sourceHeight <= 0) { sourceWidth = imgWidth; sourceHeight = imgHeight; }
    const auto analysis = analysisImage(pixels, imgWidth, imgHeight, sourceWidth, sourceHeight);
    const auto key = fingerprint(analysis);
    if (state.slope.empty() || state.processingVersion != version || state.targetGamut != targetGamut ||
        state.fingerprint != key || state.sourceWidth != sourceWidth || state.sourceHeight != sourceHeight ||
        state.workingWidth != imgWidth || state.workingHeight != imgHeight) {
        analyzeDehaze(analysis, state, version);
        state.fingerprint = key; state.processingVersion = version; state.targetGamut = targetGamut;
        state.sourceWidth = sourceWidth; state.sourceHeight = sourceHeight;
        state.workingWidth = imgWidth; state.workingHeight = imgHeight;
    }
    return state;
}

const DehazeAnalysis& resolveDehazeAnalysis(const ImageData& image, DehazeAnalysis* cache,
    int sourceWidth, int sourceHeight, ProcessingVersion version, DehazeAnalysis& scratch, TargetGamut targetGamut) {
    if (image.width <= 0 || image.height <= 0 || image.pixels.size() < size_t(image.width) * image.height) {
        scratch = {};
        return scratch;
    }
    return resolveDehazeAnalysis(image.pixels.data(), image.width, image.height, cache,
        sourceWidth, sourceHeight, version, scratch, targetGamut);
}

DehazeAnalysis buildDehazeAnalysis(const ImageData& image, int sourceWidth, int sourceHeight,
    ProcessingVersion version, TargetGamut targetGamut) {
    DehazeAnalysis state;
    if (image.width <= 0 || image.height <= 0 || image.pixels.size() < size_t(image.width) * image.height) return state;
    resolveDehazeAnalysis(image.pixels.data(), image.width, image.height, &state, sourceWidth, sourceHeight, version, state, targetGamut);
    return state;
}

void applyDehazeRowWithAnalysis(RGB* row, int count, int xOffset, int y, int imgWidth, int imgHeight,
    float amount, const DehazeAnalysis& state, const SubRectMap& roiMap) noexcept {
    if (usesBasicV5Controls(state.processingVersion)) {
        applyDehazeV5RowWithAnalysis(row, count, xOffset, y, imgWidth, imgHeight, amount, state, roiMap);
        return;
    }
    if (amount == 0 || count <= 0 || imgWidth <= 0 || imgHeight <= 0 || state.slope.empty() || state.width <= 0 || state.height <= 0) return;
    const bool basicV3 = usesBasicV3Controls(state.processingVersion);
    const bool hasRoi = roiMap.active();
    const auto a = state.airlight;
    const int sw = state.width, sh = state.height;
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    auto linearFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.decode(p.r), srgbLut.decode(p.g), srgbLut.decode(p.b));
    };
    auto encodedFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.encode(std::clamp(p.r, 0.0f, 1.0f)),
                   srgbLut.encode(std::clamp(p.g, 0.0f, 1.0f)),
                   srgbLut.encode(std::clamp(p.b, 0.0f, 1.0f)));
    };
    auto encodedExtendedFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.encode(p.r), srgbLut.encode(p.g), srgbLut.encode(p.b));
    };

    float ay = hasRoi
        ? float(roiMap.sourceY0 + (double(y) + 0.5) * roiMap.sourceSpanY / imgHeight) * sh / roiMap.fullHeight - .5f
        : (y + .5f) * sh / imgHeight - .5f;
    ay = std::clamp(ay, 0.f, float(sh - 1));
    const int y0 = int(ay), y1 = std::min(y0 + 1, sh - 1);
    const float dy = ay - y0;
    const float oneMinusDy = 1.0f - dy;
    const float* slopeRow0 = state.slope.data() + size_t(y0) * sw;
    const float* slopeRow1 = state.slope.data() + size_t(y1) * sw;
    const float* intRow0 = state.intercept.data() + size_t(y0) * sw;
    const float* intRow1 = state.intercept.data() + size_t(y1) * sw;
    const float* varRow0 = amount > 0 ? (state.variance.data() + size_t(y0) * sw) : nullptr;
    const float* varRow1 = amount > 0 ? (state.variance.data() + size_t(y1) * sw) : nullptr;

    for (int i = 0; i < count; ++i) {
        const int x = xOffset + i;
        RGB& encodedPixel = row[i];
        if (!finite(encodedPixel)) continue;
        const bool bounded = inGamut(encodedPixel);
        if (amount > 0 && !bounded) continue;
        const auto p = linearFast(encodedPixel);
        const float luma = luminance(p);
        float ax = hasRoi
            ? float(roiMap.sourceX0 + (double(x) + 0.5) * roiMap.sourceSpanX / imgWidth) * sw / roiMap.fullWidth - .5f
            : (x + .5f) * sw / imgWidth - .5f;
        ax = std::clamp(ax, 0.f, float(sw - 1));
        const int x0 = int(ax), x1 = std::min(x0 + 1, sw - 1);
        const float dx = ax - x0;
        const float oneMinusDx = 1.0f - dx;
        const float slopeSample = oneMinusDy * (oneMinusDx * slopeRow0[x0] + dx * slopeRow0[x1]) +
            dy * (oneMinusDx * slopeRow1[x0] + dx * slopeRow1[x1]);
        const float intSample = oneMinusDy * (oneMinusDx * intRow0[x0] + dx * intRow0[x1]) +
            dy * (oneMinusDx * intRow1[x0] + dx * intRow1[x1]);
        const float t = std::clamp(slopeSample * luma + intSample, basicV3 ? .2f : .5f, 1.f);
        RGB delta;
        if (amount > 0) {
            const float variance = oneMinusDy * (oneMinusDx * varRow0[x0] + dx * varRow0[x1]) +
                dy * (oneMinusDx * varRow1[x0] + dx * varRow1[x1]);
            const float flatBright = smooth((luma - .08f) / .22f) * (1 - smooth(variance / .001f));
            const float protect = basicV3 ? (luma / (luma + .015f)) * (1 - .4f * smooth((luma - .6f) / .35f)) :
                (luma / (luma + .03f)) * (1 - .8f * smooth((luma - .5f) / .4f)) * (1 - .75f * flatBright);
            const float effective = std::max(basicV3 ? .2f : .5f, 1 - amount * protect * (1 - t));
            const float gain = 1 / effective - 1;
            delta = RGB((p.r - a.r) * gain, (p.g - a.g) * gain, (p.b - a.b) * gain);
        } else {
            const float haze = basicV3 ? -amount * .6f * (.5f + .5f * (1 - t)) : -amount * .45f * (.25f + .75f * (1 - t));
            delta = RGB((a.r - p.r) * haze, (a.g - p.g) * haze, (a.b - p.b) * haze);
        }
        if (std::max({std::abs(delta.r), std::abs(delta.g), std::abs(delta.b)}) < 1e-8f) continue;
        encodedPixel = bounded ? encodedFast(amount > 0 ? softBoundedMove(p, delta) : boundedMove(p, delta)) :
            encodedExtendedFast(RGB(p.r + delta.r, p.g + delta.g, p.b + delta.b));
    }
}

void applyDehazeWithAnalysis(ImageData& image, float amount, const DehazeAnalysis& state, const SubRectMap& roiMap) {
    if (amount == 0 || image.width <= 0 || image.height <= 0 || state.slope.empty() || state.width <= 0 || state.height <= 0) return;
    if (image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) return;
    const int w = image.width, h = image.height;
    parallelRowRanges(h, w, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            RGB* row = image.pixels.data() + size_t(y) * w;
            applyDehazeRowWithAnalysis(row, w, 0, y, w, h, amount, state, roiMap);
        }
    });
}

void applyDehaze(ImageData& image, float amount, DehazeAnalysis* cache, int sourceWidth, int sourceHeight,
    ProcessingVersion version, TargetGamut targetGamut) {
    if (amount == 0 || image.width <= 0 || image.height <= 0) return;
    DehazeAnalysis local;
    const auto& state = resolveDehazeAnalysis(image, cache, sourceWidth, sourceHeight, version, local, targetGamut);
    applyDehazeWithAnalysis(image, amount, state, {});
}

float textureBlurSigma(int width, int height) {
    const float diag = std::hypot(float(std::max(1, width)), float(std::max(1, height)));
    return std::clamp(0.0012f * diag, 0.75f, 4.0f);
}

void applyTexture(ImageData& image, float amount, int sourceWidth, int sourceHeight) {
    if (!std::isfinite(amount) || amount == 0.0f || image.width <= 0 || image.height <= 0 || image.pixels.empty()) return;
    amount = std::clamp(amount, -1.0f, 1.0f);
    const int w = image.width;
    const int h = image.height;
    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    if (image.pixels.size() != count) return;

    const int diagW = sourceWidth > 0 ? sourceWidth : w;
    const int diagH = sourceHeight > 0 ? sourceHeight : h;
    const float sigma = textureBlurSigma(diagW, diagH);
    const int radius = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 2, 12);
    const int tapCount = 2 * radius + 1;

    std::vector<float> weights(static_cast<size_t>(tapCount));
    float weightSum = 0.0f;
    const float invTwoSigmaSq = 0.5f / (sigma * sigma);
    for (int k = -radius; k <= radius; ++k) {
        const float wt = std::exp(-float(k * k) * invTwoSigmaSq);
        weights[static_cast<size_t>(k + radius)] = wt;
        weightSum += wt;
    }
    for (float& wt : weights) wt /= weightSum;

    const auto& srgbLut = simd::SrgbTransferLut::instance();
    auto linearFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.decode(p.r), srgbLut.decode(p.g), srgbLut.decode(p.b));
    };
    auto encodedFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.encode(std::clamp(p.r, 0.0f, 1.0f)),
                   srgbLut.encode(std::clamp(p.g, 0.0f, 1.0f)),
                   srgbLut.encode(std::clamp(p.b, 0.0f, 1.0f)));
    };
    auto encodedExtendedFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.encode(p.r), srgbLut.encode(p.g), srgbLut.encode(p.b));
    };
    auto extractRootRow = [&](const RGB* srcRow, float* dstRoot, RGB* dstLinear) noexcept {
        for (int x = 0; x < w; ++x) {
            const RGB& enc = srcRow[x];
            if (!finite(enc)) {
                dstRoot[x] = 0.0f;
                if (dstLinear) dstLinear[x] = RGB(0.0f, 0.0f, 0.0f);
                continue;
            }
            const RGB p = linearFast(enc);
            const float lum = std::max(0.0f, luminance(p));
            if (!finite(p) || !std::isfinite(lum)) {
                dstRoot[x] = 0.0f;
                if (dstLinear) dstLinear[x] = RGB(0.0f, 0.0f, 0.0f);
                continue;
            }
            if (dstLinear) dstLinear[x] = p;
            dstRoot[x] = std::sqrt(lum);
        }
    };

    const simd::RowPartitionPlan plan = simd::RowPartitionPlan::build(w, h, radius);
    const size_t rowStride = static_cast<size_t>(w);
    const int boundaryRowsPerCut = 2 * radius;

    std::vector<float> boundaryRoot;
    if (plan.numPartitions > 1) {
        const int numCuts = plan.numPartitions - 1;
        boundaryRoot.resize(static_cast<size_t>(numCuts) *
                            static_cast<size_t>(boundaryRowsPerCut) * rowStride);
        parallelRowRanges(numCuts, w * boundaryRowsPerCut, [&](int firstCut, int lastCut) {
            for (int b = firstCut; b < lastCut; ++b) {
                const int cutRow = plan.starts[static_cast<size_t>(b + 1)];
                float* cutBase = boundaryRoot.data() +
                    static_cast<size_t>(b) * static_cast<size_t>(boundaryRowsPerCut) * rowStride;
                for (int dy = -radius; dy < radius; ++dy) {
                    const int sy = cutRow + dy;
                    const RGB* srcRow = image.pixels.data() + static_cast<size_t>(sy) * rowStride;
                    extractRootRow(srcRow, cutBase + static_cast<size_t>(dy + radius) * rowStride, nullptr);
                }
            }
        });
    }

    parallelRowRanges(plan.numPartitions, plan.colsPerPartition(w, h), [&](int firstPart, int lastPart) {
        static constexpr int kMaxTextureTaps = 25;
        const int yBegin = plan.starts[static_cast<size_t>(firstPart)];
        const int yEnd = plan.starts[static_cast<size_t>(lastPart)];
        const int linearRingSize = radius + 1;

        std::vector<float> rootRing(static_cast<size_t>(tapCount) * rowStride);
        std::vector<float> horizRing(static_cast<size_t>(tapCount) * rowStride);
        std::vector<RGB> linearRing(static_cast<size_t>(linearRingSize) * rowStride);
        std::vector<int> linearRowTag(static_cast<size_t>(linearRingSize), -1);
        std::vector<float> rowBlur(rowStride);

        auto rootSlot = [&](int rowIdx) noexcept -> float* {
            return rootRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, tapCount)) * rowStride;
        };
        auto horizSlot = [&](int rowIdx) noexcept -> float* {
            return horizRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, tapCount)) * rowStride;
        };
        auto boundaryRow = [&](int boundaryIdx, int slot) noexcept -> const float* {
            return boundaryRoot.data() +
                (static_cast<size_t>(boundaryIdx) * static_cast<size_t>(boundaryRowsPerCut) +
                 static_cast<size_t>(slot)) * rowStride;
        };
        auto loadAndConvolveHoriz = [&](int rowIdx) noexcept {
            const int sy = std::clamp(rowIdx, 0, h - 1);
            float* dstRoot = rootSlot(rowIdx);
            if (firstPart > 0 && sy < yBegin + radius) {
                std::memcpy(dstRoot, boundaryRow(firstPart - 1, sy - (yBegin - radius)),
                            rowStride * sizeof(float));
            } else if (lastPart < plan.numPartitions && sy >= yEnd - radius) {
                std::memcpy(dstRoot, boundaryRow(lastPart - 1, sy - (yEnd - radius)),
                            rowStride * sizeof(float));
            } else if (rowIdx >= h) {
                std::memcpy(dstRoot, rootSlot(h - 1), rowStride * sizeof(float));
            } else {
                const RGB* srcRow = image.pixels.data() + static_cast<size_t>(sy) * rowStride;
                RGB* dstLin = nullptr;
                if (rowIdx >= yBegin && rowIdx < yEnd) {
                    const int linSlot = simd::ringSlot(rowIdx, linearRingSize);
                    dstLin = linearRing.data() + static_cast<size_t>(linSlot) * rowStride;
                    linearRowTag[static_cast<size_t>(linSlot)] = rowIdx;
                }
                extractRootRow(srcRow, dstRoot, dstLin);
            }
            simd::convolveRowHorizontal(dstRoot, horizSlot(rowIdx), w, weights.data(), radius);
        };

        for (int m = yBegin - radius; m < yBegin + radius; ++m) {
            loadAndConvolveHoriz(m);
        }

        const float* horizPtrs[kMaxTextureTaps];
        for (int y = yBegin; y < yEnd; ++y) {
            checkProcessingCancellation();
            loadAndConvolveHoriz(y + radius);
            for (int k = -radius; k <= radius; ++k) {
                horizPtrs[k + radius] = horizSlot(y + k);
            }
            simd::convolveRowVertical(horizPtrs, rowBlur.data(), w, weights.data(), tapCount);

            const float* centerRoot = rootSlot(y);
            const int linSlot = simd::ringSlot(y, linearRingSize);
            const RGB* cachedLinear = (linearRowTag[static_cast<size_t>(linSlot)] == y)
                ? (linearRing.data() + static_cast<size_t>(linSlot) * rowStride)
                : nullptr;
            RGB* dstRow = image.pixels.data() + static_cast<size_t>(y) * rowStride;
            for (int x = 0; x < w; ++x) {
                RGB& encodedPixel = dstRow[x];
                if (!finite(encodedPixel)) continue;
                const float root = centerRoot[x];
                if (root <= 0.0f) continue;

                const float detail = root - rowBlur[static_cast<size_t>(x)];
                const float weight = smooth(root / 0.08f) * (1.0f - 0.45f * smooth((root - 0.85f) / 0.15f));
                const float delta = amount > 0.0f
                    ? 0.85f * amount * weight * (detail / (1.0f + (detail * detail) / 0.015f))
                    : 0.75f * amount * weight * detail;
                if (!std::isfinite(delta) || std::abs(delta) < 1e-8f) continue;

                const RGB p = cachedLinear ? cachedLinear[x] : linearFast(encodedPixel);
                if (!finite(p)) continue;
                const float luma = std::max(0.0f, luminance(p));
                if (!std::isfinite(luma) || luma <= 0.0f) continue;

                const float adjusted = std::max(0.0f, root + delta);
                const float gain = adjusted * adjusted / luma - 1.0f;
                if (!std::isfinite(gain)) continue;
                const bool bounded = inGamut(encodedPixel);
                if (bounded) {
                    float effGain = gain;
                    if (effGain > 0.0f) {
                        const float maxC = std::max({p.r, p.g, p.b});
                        if (maxC > 0.0f) {
                            const float maxGain = (1.0f - maxC) / maxC;
                            if (effGain > maxGain) effGain = maxGain;
                        }
                    }
                    const float factor = 1.0f + effGain;
                    encodedPixel = encodedFast(RGB(p.r * factor, p.g * factor, p.b * factor));
                } else if (gain < 0.0f) {
                    const float factor = 1.0f + gain;
                    encodedPixel = encodedExtendedFast(RGB(p.r * factor, p.g * factor, p.b * factor));
                }
            }
        }
    });
}
}
